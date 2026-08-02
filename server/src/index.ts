import { LiveSession } from './openrouter-session'
import { indexDocs, vectorSearch } from './docs-search'
import { controlPage, handleFiles, handleUploads } from './control'

export { LiveSession }

export interface Env {
	LIVE_SESSION: DurableObjectNamespace
	OPENROUTER_API_KEY: string
	OPENROUTER_MODEL?: string
	OPENROUTER_TRANSCRIPTION_MODEL?: string
	OPENROUTER_VOICE?: string
	AI?: Ai
	VECTORIZE?: VectorizeIndex
	DB: D1Database
	HISTORY_API_TOKEN: string
	ADMIN_API_TOKEN?: string
	DEVICE_AUTH_TOKEN?: string
	STORAGE?: R2Bucket
	AUDIO_STORAGE: R2Bucket
}

const LEGACY_FIRMWARE_PREFIX = 'chat-stick/firmware/'
const FIRMWARE_DEVICE_IDS = new Set(['m5-stick', 'waveshare'])
const MAX_FIRMWARE_BYTES = 4 * 1024 * 1024

type FirmwareRelease = {
	version: number
	source: 'r2' | 'd1'
	key?: string
	size?: number
	sha256?: string
}

async function findLatestFirmware(
	env: Env,
	device: string
	): Promise<FirmwareRelease | null> {
	let latest: FirmwareRelease | null = null
	if (env.STORAGE) {
		const prefixes =
			device === 'm5-stick'
				? [`chat-stick/firmware/${device}/`, LEGACY_FIRMWARE_PREFIX]
				: [`chat-stick/firmware/${device}/`]
		for (const prefix of prefixes) {
			const list = await env.STORAGE.list({ prefix })
			for (const obj of list.objects) {
				const objectName = obj.key.slice(prefix.length)
				if (objectName.includes('/')) continue
				const match = objectName.match(/^firmware-v(\d+)\.bin$/)
				if (!match) continue
				const version = Number(match[1])
				if (!latest || version > latest.version) {
					latest = { version, source: 'r2', key: obj.key, size: obj.size }
				}
			}
		}
	}
	const row = await env.DB.prepare(
		'SELECT version, size, sha256 FROM firmware_releases WHERE device = ? ORDER BY version DESC LIMIT 1',
	).bind(device).first<{ version: number; size: number; sha256: string }>()
	if (row && (!latest || row.version > latest.version)) {
		latest = { ...row, source: 'd1' }
	}
	return latest
}

export default {
	async fetch(request: Request, env: Env): Promise<Response> {
		const url = new URL(request.url)

		if (request.method === 'OPTIONS') {
			return new Response(null, { headers: corsHeaders() })
		}

			switch (url.pathname) {
			case '/control':
				return controlPage()

			case '/api/files':
			case '/api/uploads':
				if (!isAuthorizedAdminRequest(request, env)) {
					return new Response('Unauthorized', { status: 401, headers: corsHeaders() })
				}
				return url.pathname === '/api/files'
					? handleFiles(request, env)
					: handleUploads(request, env)

			case '/ws': {
				const upgrade = request.headers.get('Upgrade')
				if (upgrade !== 'websocket') {
					return new Response('Expected WebSocket', { status: 426 })
				}
				if (!isAuthorizedDeviceRequest(request, env)) {
					return new Response('Unauthorized', { status: 401 })
				}

				// Route to DO by device_id (one session per device)
				const deviceId = url.searchParams.get('device_id') || 'unknown'
				const id = env.LIVE_SESSION.idFromName(deviceId)
				const stub = env.LIVE_SESSION.get(id)
				// Forward the full URL so DO can read device_id and chat_id
				return stub.fetch(request)
			}

			// Admin: index docs into Vectorize
			case '/admin/index':
				if (!isAuthorizedAdminRequest(request, env)) {
					return new Response('Unauthorized', { status: 401, headers: corsHeaders() })
				}
				if (!env.AI || !env.VECTORIZE) return new Response('Vector search is not configured', { status: 503 })
				return indexDocs({ AI: env.AI, VECTORIZE: env.VECTORIZE })

			// Admin: test vector search
			case '/admin/search': {
				if (!isAuthorizedAdminRequest(request, env)) {
					return new Response('Unauthorized', { status: 401, headers: corsHeaders() })
				}
				const q = url.searchParams.get('q') || 'hello'
				if (!env.AI || !env.VECTORIZE) return new Response('Vector search is not configured', { status: 503 })
				return vectorSearch(q, { AI: env.AI, VECTORIZE: env.VECTORIZE })
			}

			case '/admin/firmware': {
				if (!isAuthorizedAdminRequest(request, env)) {
					return new Response('Unauthorized', { status: 401, headers: corsHeaders() })
				}
				if (request.method !== 'PUT') {
					return new Response('Method not allowed', { status: 405, headers: corsHeaders() })
				}
				const device = resolveFirmwareDevice(url)
				const version = Number(url.searchParams.get('version') || '0')
				if (!Number.isInteger(version) || version <= 0) {
					return json({ error: 'version must be a positive integer' }, { status: 400 })
				}
				const declaredSize = Number(request.headers.get('content-length') || '0')
				if (declaredSize > MAX_FIRMWARE_BYTES) {
					return json({ error: 'firmware exceeds 4 MB' }, { status: 413 })
				}
				const content = await request.arrayBuffer()
				if (!content.byteLength || content.byteLength > MAX_FIRMWARE_BYTES) {
					return json({ error: 'firmware must be between 1 byte and 4 MB' }, { status: content.byteLength ? 413 : 400 })
				}
				const sha256 = await sha256Hex(content)
				await env.DB.prepare(
					`INSERT INTO firmware_releases (device, version, size, sha256, content, notes, created_at)
					 VALUES (?, ?, ?, ?, ?, ?, datetime('now'))
					 ON CONFLICT(device, version) DO UPDATE SET size=excluded.size, sha256=excluded.sha256,
					 content=excluded.content, notes=excluded.notes, created_at=excluded.created_at`,
				).bind(device, version, content.byteLength, sha256, content, url.searchParams.get('notes') || '').run()
				return json({ ok: true, device, version, size: content.byteLength, sha256 })
			}

			case '/health':
				return new Response('ok')

			case '/ping':
				if (!isAuthorizedDeviceRequest(request, env)) {
					return new Response('Unauthorized', { status: 401, headers: corsHeaders() })
				}
				return new Response('pong', {
					headers: {
						...corsHeaders(),
						'Cache-Control': 'no-store',
						'Content-Type': 'text/plain',
					},
				})

			case '/firmware/check': {
				if (!isAuthorizedDeviceRequest(request, env)) {
					return new Response('Unauthorized', { status: 401, headers: corsHeaders() })
				}
				const currentVersion = Number(url.searchParams.get('version') || '0')
				const device = resolveFirmwareDevice(url)
				const latest = await findLatestFirmware(env, device)
				const updateAvailable = !!latest && latest.version > currentVersion
				const downloadUrl = updateAvailable && latest
					? await createFirmwareDownloadUrl(url, env, device, latest.version)
					: ''
				return json({
					available: updateAvailable,
					latest_version: latest?.version ?? currentVersion,
					notes: '',
					download_url: downloadUrl,
				})
			}

			case '/firmware/download': {
				const device = resolveFirmwareDevice(url)
				if (!(await isAuthorizedFirmwareDownloadRequest(request, env, device))) {
					return new Response('Unauthorized', { status: 401 })
				}
				const latest = await findLatestFirmware(env, device)
				if (!latest) {
					return new Response('Firmware download unavailable', { status: 404 })
				}
				const requestedVersion = Number(url.searchParams.get('version') || '0')
				if (requestedVersion && requestedVersion !== latest.version) {
					return new Response('Firmware version unavailable', { status: 404 })
				}

				if (latest.source === 'r2' && env.STORAGE && latest.key) {
					const object = await env.STORAGE.get(latest.key)
					if (!object) return new Response('Firmware not found', { status: 404 })
					const headers = new Headers()
					object.writeHttpMetadata(headers)
					headers.set('etag', object.httpEtag)
					headers.set('content-length', object.size.toString())
					headers.set('content-type', headers.get('content-type') || 'application/octet-stream')
					headers.set('content-disposition', `attachment; filename="firmware-v${latest.version}.bin"`)
					return new Response(object.body, { headers })
				}
				const row = await env.DB.prepare(
					'SELECT content, size, sha256 FROM firmware_releases WHERE device = ? AND version = ?',
				).bind(device, latest.version).first<{ content: number[]; size: number; sha256: string }>()
				if (!row) return new Response('Firmware not found', { status: 404 })
				const content = new Uint8Array(row.content)
				if (content.byteLength !== row.size) {
					return new Response('Firmware content is corrupt', { status: 500 })
				}
				return new Response(content, {
					headers: {
						'content-disposition': `attachment; filename="firmware-v${latest.version}.bin"`,
						'content-length': String(row.size),
						'content-type': 'application/octet-stream',
						'etag': `"${row.sha256}"`,
					},
				})
			}

			default: {
				// /history/:deviceId — list recent conversations
				const historyMatch = url.pathname.match(/^\/history\/(.+)$/)
				if (historyMatch) {
					const deviceId = decodeURIComponent(historyMatch[1])
					const authorized =
						isAuthorizedHistoryRequest(request, env) ||
						isAuthenticatedDeviceRequest(request, env)
					if (!authorized) {
						return new Response('Unauthorized', { status: 401, headers: corsHeaders() })
					}

					const rows = await env.DB.prepare(
						`SELECT chat_id, last_message, updated_at
						 FROM conversations
						 WHERE device_id = ? AND last_message IS NOT NULL
						 ORDER BY updated_at DESC
						 LIMIT 10`
					)
						.bind(deviceId)
						.all()
					return new Response(JSON.stringify(rows.results), {
						headers: { 'Content-Type': 'application/json' },
					})
				}

				const sessionMatch = url.pathname.match(/^\/session\/(.+)$/)
				if (sessionMatch) {
					const chatId = decodeURIComponent(sessionMatch[1])
					const row = await env.DB.prepare(
						`SELECT chat_id, device_id, last_message, updated_at
						 FROM conversations
						 WHERE chat_id = ?
						 LIMIT 1`
					)
						.bind(chatId)
						.first<{
							chat_id: string
							device_id: string
							last_message: string | null
							updated_at: string
						}>()

					if (!row) {
						return new Response('Not found', { status: 404, headers: corsHeaders() })
					}

					const authorized =
						isAuthorizedHistoryRequest(request, env) ||
						isAuthenticatedDeviceRequest(request, env)
					if (!authorized) {
						return new Response('Unauthorized', { status: 401, headers: corsHeaders() })
					}

					return new Response(
						JSON.stringify({
							chat_id: row.chat_id,
							device_id: row.device_id,
							last_message: row.last_message,
							updated_at: row.updated_at,
						}),
						{
							headers: { ...corsHeaders(), 'Content-Type': 'application/json' },
						}
					)
				}
				return new Response('Not found', { status: 404 })
			}
		}
	},
}

function corsHeaders(): HeadersInit {
	return {
		'Access-Control-Allow-Origin': '*',
		'Access-Control-Allow-Methods': 'GET, POST, PUT, OPTIONS',
		'Access-Control-Allow-Headers': 'Authorization, Content-Type, X-Admin-Token, X-Device-Token, X-History-Token',
	}
}

function json(payload: unknown, init?: ResponseInit): Response {
	return new Response(JSON.stringify(payload), {
		...init,
		headers: {
			...corsHeaders(),
			'Content-Type': 'application/json',
			...(init?.headers || {}),
		},
	})
}

function resolveFirmwareDevice(url: URL): string {
	const requested = url.searchParams.get('device') || 'm5-stick'
	return FIRMWARE_DEVICE_IDS.has(requested) ? requested : 'm5-stick'
}

async function createFirmwareDownloadUrl(
	requestUrl: URL,
	env: Env,
	device: string,
	version: number
): Promise<string> {
	const secret = env.DEVICE_AUTH_TOKEN?.trim()
	if (!secret) return ''

	const signature = await signFirmwareDownload(secret, device, version)
	const downloadUrl = new URL('/firmware/download', requestUrl.origin)
	downloadUrl.searchParams.set('device', device)
	downloadUrl.searchParams.set('version', String(version))
	downloadUrl.searchParams.set('signature', signature)
	return downloadUrl.toString()
}

async function isAuthorizedFirmwareDownloadRequest(
	request: Request,
	env: Env,
	device: string
): Promise<boolean> {
	const secret = env.DEVICE_AUTH_TOKEN?.trim()
	if (!secret) return false
	if (isAuthorizedDeviceRequest(request, env)) return true

	const url = new URL(request.url)
	const version = Number(url.searchParams.get('version') || '0')
	const signature = url.searchParams.get('signature') || ''
	if (!Number.isInteger(version) || version <= 0 || !signature) return false

	const expected = await signFirmwareDownload(secret, device, version)
	return secureTokenEquals(signature, expected)
}

async function signFirmwareDownload(
	secret: string,
	device: string,
	version: number
): Promise<string> {
	const encoder = new TextEncoder()
	const key = await crypto.subtle.importKey(
		'raw',
		encoder.encode(secret),
		{ name: 'HMAC', hash: 'SHA-256' },
		false,
		['sign']
	)
	const bytes = new Uint8Array(
		await crypto.subtle.sign('HMAC', key, encoder.encode(`${device}:${version}`))
	)
	let binary = ''
	for (const byte of bytes) binary += String.fromCharCode(byte)
	return btoa(binary).replace(/\+/g, '-').replace(/\//g, '_').replace(/=+$/, '')
}

function isAuthorizedHistoryRequest(request: Request, env: Env): boolean {
	const configuredToken = env.HISTORY_API_TOKEN?.trim()
	if (!configuredToken) return false

	const providedToken = getRequestToken(request, {
		headerNames: ['X-History-Token'],
		queryNames: ['token'],
	})

	return secureTokenEquals(providedToken, configuredToken)
}

function isAuthorizedAdminRequest(request: Request, env: Env): boolean {
	const configuredToken = (env.ADMIN_API_TOKEN || env.HISTORY_API_TOKEN || '').trim()
	if (!configuredToken) return false

	const providedToken = getRequestToken(request, {
		headerNames: ['X-Admin-Token', 'X-History-Token'],
		queryNames: ['admin_token', 'token'],
	})

	return secureTokenEquals(providedToken, configuredToken)
}

function isAuthorizedDeviceRequest(request: Request, env: Env): boolean {
	const configuredToken = env.DEVICE_AUTH_TOKEN?.trim()
	if (!configuredToken) return true

	const providedToken = getRequestToken(request, {
		headerNames: ['X-Device-Token'],
		queryNames: ['device_token'],
	})

	return secureTokenEquals(providedToken, configuredToken)
}

function isAuthenticatedDeviceRequest(request: Request, env: Env): boolean {
	return Boolean(env.DEVICE_AUTH_TOKEN?.trim()) && isAuthorizedDeviceRequest(request, env)
}

function getRequestToken(
	request: Request,
	options: { headerNames: string[]; queryNames: string[] }
): string {
	for (const headerName of options.headerNames) {
		const value = request.headers.get(headerName)
		if (value) return value.trim()
	}

	const auth = request.headers.get('Authorization') || ''
	const bearer = auth.match(/^Bearer\s+(.+)$/i)?.[1]
	if (bearer) return bearer.trim()

	const url = new URL(request.url)
	for (const queryName of options.queryNames) {
		const value = url.searchParams.get(queryName)
		if (value) return value.trim()
	}

	return ''
}

function secureTokenEquals(providedToken: string, configuredToken: string): boolean {
	if (!providedToken || providedToken.length !== configuredToken.length) return false

	let diff = 0
	for (let i = 0; i < configuredToken.length; i++) {
		diff |= configuredToken.charCodeAt(i) ^ providedToken.charCodeAt(i)
	}
	return diff === 0
}

async function sha256Hex(content: ArrayBuffer): Promise<string> {
	const digest = new Uint8Array(await crypto.subtle.digest('SHA-256', content))
	return [...digest].map((byte) => byte.toString(16).padStart(2, '0')).join('')
}
