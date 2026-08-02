import {
	MAX_FILE_BYTES,
	appendFile,
	ensureUserInstructionsFile,
	listFiles,
	readFile,
	searchFiles,
	writeFile,
} from './files'
import { searchDocsKeyword } from './docs-search'

interface Env {
	OPENROUTER_API_KEY: string
	OPENROUTER_MODEL?: string
	OPENROUTER_TRANSCRIPTION_MODEL?: string
	OPENROUTER_VOICE?: string
	DB: D1Database
	AUDIO_STORAGE: R2Bucket
}

type StoredMessage = { role?: string; content?: unknown }
type AudioContent = {
	type: 'input_audio'
	input_audio: { data: string; format: 'wav' }
}
type ToolCall = {
	id: string
	type: 'function'
	function: { name: string; arguments: string }
}
type OpenRouterMessage = {
	role: 'system' | 'user' | 'assistant' | 'tool'
	content?: string | AudioContent[] | null
	tool_calls?: ToolCall[]
	tool_call_id?: string
}
type StreamChunk = {
	error?: { message?: string; code?: string }
	choices?: Array<{
		delta?: {
			content?: string | null
			audio?: { id?: string; data?: string; transcript?: string }
			tool_calls?: Array<{
				index: number
				id?: string
				type?: 'function'
				function?: { name?: string; arguments?: string }
			}>
		}
		finish_reason?: string | null
	}>
}

const OPENROUTER_URL = 'https://openrouter.ai/api/v1/chat/completions'
const OPENROUTER_TRANSCRIPTION_URL = 'https://openrouter.ai/api/v1/audio/transcriptions'
const DEFAULT_MODEL = 'openai/gpt-audio'
const DEFAULT_TRANSCRIPTION_MODEL = 'openai/gpt-4o-transcribe'
const DEFAULT_VOICE = 'alloy'
const DEVICE_ID_FALLBACK = 'waveshare-amoled18-live'
const MIN_TURN_BYTES = 6400
const MAX_TURN_BYTES = 1_000_000
const MAX_TOOL_ROUNDS = 4
const MAX_OUTPUT_TOKENS = 400

const tool = (
	name: string,
	description: string,
	properties: Record<string, unknown> = {},
	required: string[] = [],
) => ({
	type: 'function' as const,
	function: {
		name,
		description,
		parameters: { type: 'object', properties, required, additionalProperties: false },
	},
})

const TOOLS = [
	tool('set_brightness', 'Set display brightness from 0 to 255.', {
		level: { type: 'integer', minimum: 0, maximum: 255 },
	}, ['level']),
	tool('set_volume', 'Set speaker volume from 0 to 255.', {
		level: { type: 'integer', minimum: 0, maximum: 255 },
	}, ['level']),
	tool('set_speaker', 'Select the internal or external speaker when supported.', {
		mode: { type: 'string', enum: ['internal', 'external'] },
	}, ['mode']),
	tool('set_external_speaker_gain', 'Set external speaker gain from 1 to 64 when supported.', {
		gain: { type: 'integer', minimum: 1, maximum: 64 },
	}, ['gain']),
	tool('show_text', 'Show short text on the device display.', {
		text: { type: 'string' },
	}, ['text']),
	tool('play_sound', 'Play a named device sound effect.', {
		sound: { type: 'string' },
	}, ['sound']),
	tool('play_melody', 'Play a short note sequence.', {
		notes: { type: 'string' },
	}, ['notes']),
	tool('power_off', 'Power off the device.'),
	tool('get_device_status', 'Read battery, volume, brightness, firmware, and power status.'),
	tool('set_timer', 'Start a persistent countdown timer.', {
		duration_seconds: { type: 'integer', minimum: 1, maximum: 86400 },
		name: { type: 'string' },
	}, ['duration_seconds']),
	tool('list_timers', 'List active device timers.'),
	tool('cancel_timer', 'Cancel a timer by id, or all timers.', {
		id: { type: 'integer' },
		all: { type: 'boolean' },
	}),
	tool('extend_timer', 'Extend a timer by id.', {
		id: { type: 'integer' },
		delta_seconds: { type: 'integer' },
	}, ['id', 'delta_seconds']),
	tool('search_docs', 'Search the bundled Chat Stick documentation.', {
		query: { type: 'string' },
	}, ['query']),
	tool('list_files', 'List durable files saved for this device.'),
	tool('read_file', 'Read a durable text file.', { path: { type: 'string' } }, ['path']),
	tool('write_file', 'Create or replace a durable text file.', {
		path: { type: 'string' },
		content: { type: 'string' },
	}, ['path', 'content']),
	tool('append_to_file', 'Append text to a durable file.', {
		path: { type: 'string' },
		content: { type: 'string' },
	}, ['path', 'content']),
	tool('search_files', 'Search all durable files for text.', {
		query: { type: 'string' },
	}, ['query']),
]

const FILE_TOOLS = new Set([
	'list_files',
	'read_file',
	'write_file',
	'append_to_file',
	'search_files',
])

export class LiveSession {
	private state: DurableObjectState
	private env: Env
	private deviceWs: WebSocket | null = null
	private deviceId = DEVICE_ID_FALLBACK
	private chatId = ''
	private recording = false
	private transcriptOnlyTurn = false
	private audioChunks: ArrayBuffer[] = []
	private audioBytes = 0
	private responseActive = false
	private activeRequest: AbortController | null = null
	private turnSerial = 0
	private toolWaiters = new Map<
		string,
		{ resolve: (value: unknown) => void; timer: ReturnType<typeof setTimeout> }
	>()

	constructor(state: DurableObjectState, env: Env) {
		this.state = state
		this.env = env
	}

	async fetch(request: Request): Promise<Response> {
		const url = new URL(request.url)
		this.deviceId = url.searchParams.get('device_id') || DEVICE_ID_FALLBACK
		this.chatId = url.searchParams.get('chat_id') || crypto.randomUUID()

		this.cleanup()
		const [client, server] = Object.values(new WebSocketPair())
		server.accept()
		this.deviceWs = server
		this.send({ type: 'session', chatId: this.chatId })
		this.send({ type: 'server_ready' })
		this.send({ type: 'ready' })
		server.addEventListener('message', (event) => {
			this.onDeviceMessage(event.data).catch((error) => this.fail(error))
		})
		server.addEventListener('close', () => this.cleanup())
		server.addEventListener('error', () => this.cleanup())
		return new Response(null, { status: 101, webSocket: client })
	}

	private async onDeviceMessage(data: string | ArrayBuffer) {
		if (data instanceof ArrayBuffer) {
			if (!this.recording || this.audioBytes + data.byteLength > MAX_TURN_BYTES) return
			this.audioChunks.push(data)
			this.audioBytes += data.byteLength
			return
		}

		const message = JSON.parse(data) as Record<string, unknown>
		if (message.type === 'start' || message.type === 'dictation_start') {
			this.cancelActiveTurn()
			this.send({ type: 'drop_audio' })
			this.recording = true
			this.transcriptOnlyTurn =
				message.type === 'dictation_start' || message.transcript_only === true
			this.audioChunks = []
			this.audioBytes = 0
			return
		}
		if (message.type === 'stop') {
			this.recording = false
			const transcriptOnly = this.transcriptOnlyTurn
			this.transcriptOnlyTurn = false
			if (this.audioBytes < MIN_TURN_BYTES) {
				this.send({ type: 'ignore_audio', reason: 'too_short', bytes: this.audioBytes })
				return
			}
			const pcmBytes = this.audioBytes
			const wav16k = pcm16ToWav(concatBuffers(this.audioChunks, pcmBytes))
			this.audioChunks = []
			this.audioBytes = 0
			this.state.waitUntil(
				this.storeAudioCapture(wav16k, pcmBytes, transcriptOnly).catch((error) =>
					console.error('[AudioStorage] upload failed', error)
				)
			)
			await this.runTurn({ audio: bufferToBase64(wav16k) }, transcriptOnly)
			return
		}
		if (message.type === 'text' && typeof message.content === 'string' && message.content.trim()) {
			if (this.responseActive) return
			await this.runTurn({ text: message.content.trim() })
			return
		}
		if (message.type === 'tool_response' && typeof message.id === 'string') {
			const waiter = this.toolWaiters.get(message.id)
			if (waiter) {
				clearTimeout(waiter.timer)
				this.toolWaiters.delete(message.id)
				waiter.resolve(message.result)
			}
		}
	}

	private async storeAudioCapture(
		wav16k: ArrayBuffer,
		pcmBytes: number,
		transcriptOnly: boolean,
	) {
		const recordedAt = new Date()
		const datePath = recordedAt.toISOString().slice(0, 10).replaceAll('-', '/')
		const safeDeviceId = this.deviceId.replace(/[^a-zA-Z0-9._-]/g, '_').slice(0, 96)
		const key = `raw-audio/${safeDeviceId}/${datePath}/${recordedAt.getTime()}-${crypto.randomUUID()}.wav`
		await this.env.AUDIO_STORAGE.put(key, wav16k, {
			httpMetadata: { contentType: 'audio/wav' },
			customMetadata: {
				device_id: this.deviceId.slice(0, 256),
				chat_id: this.chatId.slice(0, 256),
				mode: transcriptOnly ? 'dictation' : 'chat',
				recorded_at: recordedAt.toISOString(),
				source_format: 'pcm_s16le_16000hz_mono',
				pcm_bytes: String(pcmBytes),
			},
		})
		console.log(`[AudioStorage] stored ${key} (${pcmBytes} PCM bytes)`)
	}

	private async runTurn(input: { text?: string; audio?: string }, transcriptOnly = false) {
		if (this.responseActive) return
		const turnId = ++this.turnSerial
		const controller = new AbortController()
		this.activeRequest = controller
		this.responseActive = true

		if (transcriptOnly) {
			try {
				const text = input.audio
					? await this.transcribeAudio(input.audio, controller.signal)
					: (input.text || '')
				if (text && this.turnSerial === turnId) {
					this.send({ type: 'transcript', source: 'dictation', text })
				}
			} catch (error) {
				if (!isAbortError(error) && this.turnSerial === turnId) throw error
			} finally {
				if (this.turnSerial === turnId) {
					this.activeRequest = null
					this.responseActive = false
					this.send({ type: 'turn_complete' })
				}
			}
			return
		}

		let userText = input.text || ''
		if (userText) this.send({ type: 'transcript', source: 'user', text: userText })

		const transcription = input.audio
			? this.transcribeAudio(input.audio, controller.signal)
				.then((text) => {
					if (text && this.turnSerial === turnId) {
						userText = text
						this.send({ type: 'transcript', source: 'user', text })
					}
					return text
				})
				.catch((error) => {
					if (!isAbortError(error)) console.warn('[OpenRouter] transcription failed', error)
					return ''
				})
			: Promise.resolve(userText)

		try {
			const messages = await this.buildMessages(input)
			const assistantText = await this.completeWithTools(messages, controller.signal)
			await transcription
			if (this.turnSerial !== turnId) return
			const finalText = assistantText.trim() || 'Done.'
			this.send({ type: 'transcript', source: 'model', text: finalText })
			await this.saveExchange(userText || '[voice]', finalText)
		} catch (error) {
			if (!isAbortError(error) && this.turnSerial === turnId) throw error
		} finally {
			if (this.turnSerial === turnId) {
				this.activeRequest = null
				this.responseActive = false
				this.send({ type: 'turn_complete' })
			}
		}
	}

	private async buildMessages(input: { text?: string; audio?: string }): Promise<OpenRouterMessage[]> {
		const instructions = await ensureUserInstructionsFile(this.env.DB, this.deviceId)
		const row = await this.env.DB.prepare(
			'SELECT messages FROM conversations WHERE chat_id = ? AND device_id = ?',
		).bind(this.chatId, this.deviceId).first<{ messages: string }>()
		let history: StoredMessage[] = []
		try { history = row?.messages ? JSON.parse(row.messages).slice(-8) : [] } catch { /* no history */ }

		const messages: OpenRouterMessage[] = [{
			role: 'system',
			content:
				'You are a concise voice assistant on a Waveshare ESP32-S3 Touch AMOLED 1.8. ' +
				'Replies are spoken, so answer in one or two short sentences unless asked for detail. ' +
				'Use device tools when asked. Use show_text for information the user should read. ' +
				'Durable user preferences follow:\n' + instructions.content,
		}]
		for (const message of history) {
			if ((message.role === 'user' || message.role === 'assistant') && typeof message.content === 'string') {
				messages.push({ role: message.role, content: message.content })
			}
		}
		if (input.audio) {
			messages.push({
				role: 'user',
				content: [{ type: 'input_audio', input_audio: { data: input.audio, format: 'wav' } }],
			})
		} else {
			messages.push({ role: 'user', content: input.text || '' })
		}
		return messages
	}

	private async completeWithTools(messages: OpenRouterMessage[], signal: AbortSignal): Promise<string> {
		let transcript = ''
		for (let round = 0; round <= MAX_TOOL_ROUNDS; round++) {
			const result = await this.streamCompletion(messages, signal)
			transcript += result.text
			if (!result.toolCalls.length) return transcript
			if (round === MAX_TOOL_ROUNDS) throw new Error('OpenRouter exceeded the tool-call round limit')

			messages.push({ role: 'assistant', content: null, tool_calls: result.toolCalls })
			for (const call of result.toolCalls) {
				let args: Record<string, unknown> = {}
				try { args = JSON.parse(call.function.arguments || '{}') } catch { /* invalid model args */ }
				const toolResult = await this.executeTool(call.id, call.function.name, args)
				messages.push({
					role: 'tool',
					tool_call_id: call.id,
					content: JSON.stringify(toolResult),
				})
			}
		}
		return transcript
	}

	private async streamCompletion(
		messages: OpenRouterMessage[],
		signal: AbortSignal,
	): Promise<{ text: string; toolCalls: ToolCall[] }> {
		const response = await fetch(OPENROUTER_URL, {
			method: 'POST',
			headers: this.openRouterHeaders(),
			body: JSON.stringify({
				model: this.env.OPENROUTER_MODEL || DEFAULT_MODEL,
				messages,
				modalities: ['text', 'audio'],
				audio: { voice: this.env.OPENROUTER_VOICE || DEFAULT_VOICE, format: 'pcm16' },
				max_tokens: MAX_OUTPUT_TOKENS,
				stream: true,
				tools: TOOLS,
				tool_choice: 'auto',
			}),
			signal,
		})
		if (!response.ok) {
			throw new Error(`OpenRouter request failed: HTTP ${response.status} ${await response.text()}`)
		}
		if (!response.body) throw new Error('OpenRouter returned no response stream')

		let text = ''
		const toolCalls = new Map<number, ToolCall>()
		await readSse(response.body, (chunk) => {
			if (chunk.error) throw new Error(chunk.error.message || chunk.error.code || 'OpenRouter stream error')
			const delta = chunk.choices?.[0]?.delta
			if (!delta) return
			if (delta.audio?.data) this.deviceWs?.send(base64ToBuffer(delta.audio.data))
			if (delta.audio?.transcript) text += delta.audio.transcript
			if (delta.content) text += delta.content
			for (const part of delta.tool_calls || []) {
				const current = toolCalls.get(part.index) || {
					id: '',
					type: 'function' as const,
					function: { name: '', arguments: '' },
				}
				if (part.id) current.id = part.id
				if (part.function?.name) current.function.name = part.function.name
				if (part.function?.arguments) current.function.arguments += part.function.arguments
				toolCalls.set(part.index, current)
			}
		})

		return {
			text,
			toolCalls: [...toolCalls.values()].filter((call) => call.id && call.function.name),
		}
	}

	private async transcribeAudio(audio: string, signal: AbortSignal): Promise<string> {
		const response = await fetch(OPENROUTER_TRANSCRIPTION_URL, {
			method: 'POST',
			headers: this.openRouterHeaders(),
			body: JSON.stringify({
				model: this.env.OPENROUTER_TRANSCRIPTION_MODEL || DEFAULT_TRANSCRIPTION_MODEL,
				input_audio: { data: audio, format: 'wav' },
			}),
			signal,
		})
		if (!response.ok) throw new Error(`transcription HTTP ${response.status}: ${await response.text()}`)
		const result = await response.json() as { text?: string }
		return result.text?.trim() || ''
	}

	private openRouterHeaders(): HeadersInit {
		return {
			Authorization: `Bearer ${this.env.OPENROUTER_API_KEY}`,
			'Content-Type': 'application/json',
			'HTTP-Referer': 'https://chat-stick-umang.umg-bhalla88.workers.dev',
			'X-Title': 'Chat Stick',
		}
	}

	private async executeTool(id: string, name: string, args: Record<string, unknown>) {
		const started = Date.now()
		let result: unknown
		let handledBy = 'device'
		let status = 'ok'
		let error = ''
		try {
			if (FILE_TOOLS.has(name)) {
				handledBy = 'server'
				result = await this.executeFileTool(name, args)
			} else if (name === 'search_docs') {
				handledBy = 'server'
				const query = String(args.query || '').trim()
				result = { results: query ? searchDocsKeyword(query, 3) : [] }
			} else {
				result = await new Promise<unknown>((resolve) => {
					const timer = setTimeout(() => {
						this.toolWaiters.delete(id)
						resolve({ error: `device tool timed out: ${name}` })
					}, 15_000)
					this.toolWaiters.set(id, { resolve, timer })
					this.send({ type: 'tool_call', id, name, args })
				})
			}
			if (result && typeof result === 'object' && 'error' in result) status = 'error'
			return result
		} catch (caught) {
			status = 'error'
			error = String(caught)
			result = { error }
			return result
		} finally {
			await this.env.DB.prepare(
				`INSERT INTO tool_log
				 (device_id, chat_id, tool_name, args, result, handled_by, status, error, duration_ms)
				 VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?)`,
			).bind(
				this.deviceId,
				this.chatId,
				name,
				JSON.stringify(args),
				JSON.stringify(result),
				handledBy,
				status,
				error || null,
				Date.now() - started,
			).run().catch((logError) => console.warn('[OpenRouter] tool log failed', logError))
		}
	}

	private async executeFileTool(name: string, args: Record<string, unknown>) {
		await ensureUserInstructionsFile(this.env.DB, this.deviceId)
		const path = typeof args.path === 'string' ? args.path.trim() : ''
		const content = typeof args.content === 'string' ? args.content : ''
		if (name === 'list_files') return { files: await listFiles(this.env.DB, this.deviceId) }
		if (name === 'read_file') {
			return path ? (await readFile(this.env.DB, this.deviceId, path)) || { error: 'not found' } : { error: 'path required' }
		}
		if (name === 'search_files') {
			return { hits: await searchFiles(this.env.DB, this.deviceId, String(args.query || '')) }
		}
		if (!path) return { error: 'path required' }
		const existing = await readFile(this.env.DB, this.deviceId, path)
		const size = name === 'append_to_file' ? (existing?.content.length || 0) + content.length : content.length
		if (size > MAX_FILE_BYTES) return { error: `file exceeds ${MAX_FILE_BYTES} bytes` }
		if (name === 'append_to_file') await appendFile(this.env.DB, this.deviceId, path, content)
		else await writeFile(this.env.DB, this.deviceId, path, content)
		return { ok: true, path, size }
	}

	private async saveExchange(user: string, assistant: string) {
		const row = await this.env.DB.prepare('SELECT messages FROM conversations WHERE chat_id = ?')
			.bind(this.chatId).first<{ messages: string }>()
		let messages: StoredMessage[] = []
		try { messages = row?.messages ? JSON.parse(row.messages) : [] } catch { /* no history */ }
		messages.push({ role: 'user', content: user }, { role: 'assistant', content: assistant })
		messages = messages.slice(-20)
		await this.env.DB.prepare(
			`INSERT INTO conversations (chat_id, device_id, messages, last_message, updated_at)
			 VALUES (?, ?, ?, ?, datetime('now'))
			 ON CONFLICT(chat_id) DO UPDATE SET messages=excluded.messages,
			 last_message=excluded.last_message, updated_at=excluded.updated_at`,
		).bind(this.chatId, this.deviceId, JSON.stringify(messages), assistant).run()
		await this.env.DB.prepare(
			'INSERT INTO message_log (device_id, chat_id, user_text, assistant_text) VALUES (?, ?, ?, ?)',
		).bind(this.deviceId, this.chatId, user, assistant).run()
	}

	private cancelActiveTurn() {
		this.turnSerial++
		this.activeRequest?.abort()
		this.activeRequest = null
		this.responseActive = false
		this.cancelToolWaiters('turn cancelled')
	}

	private cancelToolWaiters(reason: string) {
		for (const waiter of this.toolWaiters.values()) {
			clearTimeout(waiter.timer)
			waiter.resolve({ error: reason })
		}
		this.toolWaiters.clear()
	}

	private send(message: Record<string, unknown>) {
		this.deviceWs?.send(JSON.stringify(message))
	}

	private fail(error: unknown) {
		if (isAbortError(error)) return
		console.error('[OpenRouter]', error)
		this.responseActive = false
		this.send({ type: 'error', category: 'openrouter_unavailable', message: String(error) })
		this.send({ type: 'turn_complete' })
	}

	private cleanup() {
		this.cancelActiveTurn()
		this.deviceWs = null
		this.recording = false
		this.transcriptOnlyTurn = false
		this.audioChunks = []
		this.audioBytes = 0
	}
}

async function readSse(stream: ReadableStream<Uint8Array>, onChunk: (chunk: StreamChunk) => void) {
	const reader = stream.getReader()
	const decoder = new TextDecoder()
	let buffer = ''
	while (true) {
		const { done, value } = await reader.read()
		buffer += decoder.decode(value || new Uint8Array(), { stream: !done })
		let newline = buffer.indexOf('\n')
		while (newline !== -1) {
			const line = buffer.slice(0, newline).replace(/\r$/, '')
			buffer = buffer.slice(newline + 1)
			if (line.startsWith('data: ')) {
				const data = line.slice(6)
				if (data !== '[DONE]') onChunk(JSON.parse(data) as StreamChunk)
			}
			newline = buffer.indexOf('\n')
		}
		if (done) break
	}
}

function concatBuffers(chunks: ArrayBuffer[], length: number): ArrayBuffer {
	const output = new Uint8Array(length)
	let offset = 0
	for (const chunk of chunks) {
		output.set(new Uint8Array(chunk), offset)
		offset += chunk.byteLength
	}
	return output.buffer
}

function pcm16ToWav(pcm: ArrayBuffer): ArrayBuffer {
	const wav = new ArrayBuffer(44 + pcm.byteLength)
	const view = new DataView(wav)
	const ascii = (offset: number, value: string) => {
		for (let i = 0; i < value.length; i++) view.setUint8(offset + i, value.charCodeAt(i))
	}
	ascii(0, 'RIFF')
	view.setUint32(4, 36 + pcm.byteLength, true)
	ascii(8, 'WAVE')
	ascii(12, 'fmt ')
	view.setUint32(16, 16, true)
	view.setUint16(20, 1, true)
	view.setUint16(22, 1, true)
	view.setUint32(24, 16_000, true)
	view.setUint32(28, 32_000, true)
	view.setUint16(32, 2, true)
	view.setUint16(34, 16, true)
	ascii(36, 'data')
	view.setUint32(40, pcm.byteLength, true)
	new Uint8Array(wav, 44).set(new Uint8Array(pcm))
	return wav
}

function bufferToBase64(buffer: ArrayBuffer): string {
	const bytes = new Uint8Array(buffer)
	let binary = ''
	for (let offset = 0; offset < bytes.length; offset += 8192) {
		binary += String.fromCharCode(...bytes.subarray(offset, offset + 8192))
	}
	return btoa(binary)
}

function base64ToBuffer(value: string): ArrayBuffer {
	const binary = atob(value)
	const bytes = new Uint8Array(binary.length)
	for (let i = 0; i < binary.length; i++) bytes[i] = binary.charCodeAt(i)
	return bytes.buffer
}

function isAbortError(error: unknown): boolean {
	return error instanceof Error && error.name === 'AbortError'
}
