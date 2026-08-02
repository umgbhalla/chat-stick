import assert from 'node:assert/strict'
import { readFileSync } from 'node:fs'

const origin = process.env.CHAT_STICK_ORIGIN || 'https://chat-stick-umang.umg-bhalla88.workers.dev'
const deviceId = 'waveshare-amoled18-emulator'
const deviceToken = process.env.DEVICE_AUTH_TOKEN
const adminToken = process.env.ADMIN_API_TOKEN
const inputPcm = process.env.CHAT_STICK_INPUT_PCM
const dictation = process.env.CHAT_STICK_DICTATION === '1'
assert(deviceToken, 'source .dev.vars before running the emulator')
assert(!dictation || inputPcm, 'CHAT_STICK_DICTATION=1 requires CHAT_STICK_INPUT_PCM')

if (!dictation) {
	assert(adminToken, 'source .dev.vars before running the infrastructure emulator')
	const adminHeaders = { 'X-Admin-Token': adminToken }
	const unauthorized = await fetch(`${origin}/api/files?device_id=${deviceId}`)
	assert.equal(unauthorized.status, 401)

	const page = await fetch(`${origin}/control`)
	assert.equal(page.status, 200)
	assert.match(await page.text(), /Chat Stick/)

	const fileUrl = `${origin}/api/files?device_id=${deviceId}&path=emulator-check.txt`
	let response = await fetch(fileUrl, { method: 'PUT', headers: adminHeaders, body: 'durable emulator check' })
	assert.equal(response.status, 200)
	response = await fetch(fileUrl, { headers: adminHeaders })
	assert.equal((await response.json()).content, 'durable emulator check')

	const uploadUrl = `${origin}/api/uploads?device_id=${deviceId}&name=emulator-check.bin`
	response = await fetch(uploadUrl, {
		method: 'PUT',
		headers: { ...adminHeaders, 'Content-Type': 'application/octet-stream' },
		body: new Uint8Array([0x43, 0x53, 0x01]),
	})
	assert.equal(response.status, 200)
	response = await fetch(`${origin}/api/uploads?device_id=${deviceId}`, { headers: adminHeaders })
	assert((await response.json()).files.some((file) => file.name === 'emulator-check.bin'))
}

const wsUrl = origin.replace(/^http/, 'ws') +
	`/ws?device_id=${encodeURIComponent(deviceId)}&device_token=${encodeURIComponent(deviceToken)}`
const result = await new Promise((resolve, reject) => {
	const ws = new WebSocket(wsUrl)
	const seen = { ready: false, tool: false, transcript: '', audioBytes: 0 }
	const timeout = setTimeout(() => { ws.close(); reject(new Error('device turn timed out')) }, 45_000)
	ws.binaryType = 'arraybuffer'
	ws.onmessage = (event) => {
		if (event.data instanceof ArrayBuffer) {
			seen.audioBytes += event.data.byteLength
			return
		}
		const message = JSON.parse(event.data)
		if (message.type === 'ready' && !seen.ready) {
			seen.ready = true
			if (inputPcm) {
				const audio = readFileSync(inputPcm)
				assert(audio.length >= 6400, 'CHAT_STICK_INPUT_PCM must be 16-bit mono 16 kHz raw PCM')
				ws.send(JSON.stringify({ type: dictation ? 'dictation_start' : 'start' }))
				for (let offset = 0; offset < audio.length; offset += 8192) {
					ws.send(audio.subarray(offset, offset + 8192))
				}
				ws.send(JSON.stringify({ type: 'stop' }))
			} else {
				ws.send(JSON.stringify({ type: 'text', content: 'You must call set_brightness with level 42. After the tool succeeds, say exactly: infrastructure check passed.' }))
			}
		} else if (message.type === 'tool_call') {
			seen.tool = message.name === 'set_brightness' && message.args?.level === 42
			ws.send(JSON.stringify({ type: 'tool_response', id: message.id, result: { ok: true } }))
		} else if (message.type === 'transcript' &&
			(message.source === 'model' || message.source === 'dictation')) {
			seen.transcript = message.text
		} else if (message.type === 'error') {
			clearTimeout(timeout)
			reject(new Error(message.message || message.category))
		} else if (message.type === 'turn_complete') {
			clearTimeout(timeout)
			ws.close()
			resolve(seen)
		}
	}
	ws.onerror = () => { clearTimeout(timeout); reject(new Error('websocket failed')) }
})

assert(result.ready)
if (dictation) {
	assert(result.transcript, 'dedicated transcription returned no text')
	assert.equal(result.tool, false, 'dictation unexpectedly entered the agent tool loop')
	assert.equal(result.audioBytes, 0, 'dictation unexpectedly generated TTS audio')
} else {
	assert(result.tool, `model did not issue the expected brightness tool call: ${JSON.stringify(result)}`)
	assert.match(result.transcript, /infrastructure check passed/i)
	assert(result.audioBytes > 1000, 'TTS returned no useful PCM audio')
}
console.log(JSON.stringify({ ok: true, ...result }))
process.exit(0)
