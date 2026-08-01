import { MAX_FILE_BYTES, listFiles, readFile, writeFile } from './files'

interface ControlEnv {
	DB: D1Database
	STORAGE?: R2Bucket
}

const MAX_UPLOAD_BYTES = 1024 * 1024

export function controlPage(): Response {
	return new Response(CONTROL_HTML, {
		headers: { 'Content-Type': 'text/html; charset=utf-8', 'Cache-Control': 'no-store' },
	})
}

export async function handleFiles(request: Request, env: ControlEnv): Promise<Response> {
	const url = new URL(request.url)
	const deviceId = cleanDeviceId(url.searchParams.get('device_id'))
	if (!deviceId) return json({ error: 'device_id required' }, 400)
	const path = cleanPath(url.searchParams.get('path'))

	if (request.method === 'GET') {
		if (!path) return json({ files: await listFiles(env.DB, deviceId) })
		const file = await readFile(env.DB, deviceId, path)
		return file ? json({ path, ...file }) : json({ error: 'not found' }, 404)
	}
	if (request.method === 'PUT') {
		if (!path) return json({ error: 'path required' }, 400)
		const content = await request.text()
		if (new TextEncoder().encode(content).byteLength > MAX_FILE_BYTES) {
			return json({ error: `file exceeds ${MAX_FILE_BYTES} bytes` }, 413)
		}
		await writeFile(env.DB, deviceId, path, content)
		return json({ ok: true, path })
	}
	return json({ error: 'method not allowed' }, 405)
}

export async function handleUploads(request: Request, env: ControlEnv): Promise<Response> {
	const url = new URL(request.url)
	const deviceId = cleanDeviceId(url.searchParams.get('device_id'))
	if (!deviceId) return json({ error: 'device_id required' }, 400)
	const prefix = `chat-stick/assets/${deviceId}/uploads/`

	if (request.method === 'GET') {
		if (!env.STORAGE) {
			const listed = await env.DB.prepare(
				'SELECT name, size, content_type, updated_at AS uploaded FROM uploads WHERE device_id = ? ORDER BY updated_at DESC LIMIT 100',
			).bind(deviceId).all()
			return json({ files: listed.results })
		}
		const listed = await env.STORAGE.list({ prefix, limit: 100 })
		return json({
			files: listed.objects.map((object) => ({
				name: object.key.slice(prefix.length),
				size: object.size,
				uploaded: object.uploaded,
			})),
		})
	}
	if (request.method === 'PUT') {
		const name = cleanPath(url.searchParams.get('name'))
		if (!name) return json({ error: 'name required' }, 400)
		const length = Number(request.headers.get('Content-Length') || '0')
		if (length > MAX_UPLOAD_BYTES) return json({ error: 'upload exceeds 1 MB' }, 413)
		const body = await request.arrayBuffer()
		if (body.byteLength > MAX_UPLOAD_BYTES) return json({ error: 'upload exceeds 1 MB' }, 413)
		const contentType = request.headers.get('Content-Type') || 'application/octet-stream'
		if (env.STORAGE) {
			await env.STORAGE.put(prefix + name, body, { httpMetadata: { contentType } })
		} else {
			await env.DB.prepare(
				`INSERT INTO uploads (device_id, name, content_type, size, content, updated_at)
				 VALUES (?, ?, ?, ?, ?, datetime('now'))
				 ON CONFLICT(device_id, name) DO UPDATE SET content_type=excluded.content_type,
				 size=excluded.size, content=excluded.content, updated_at=excluded.updated_at`,
			).bind(deviceId, name, contentType, body.byteLength, body).run()
		}
		return json({ ok: true, name, size: body.byteLength })
	}
	return json({ error: 'method not allowed' }, 405)
}

function cleanDeviceId(value: string | null): string {
	return value?.trim().replace(/[^a-zA-Z0-9_-]/g, '').slice(0, 80) || ''
}

function cleanPath(value: string | null): string {
	const path = value?.trim().replace(/^\/+/, '').slice(0, 160) || ''
	return !path || path.split('/').some((part) => !part || part === '.' || part === '..') ? '' : path
}

function json(value: unknown, status = 200): Response {
	return new Response(JSON.stringify(value), {
		status,
		headers: { 'Content-Type': 'application/json', 'Cache-Control': 'no-store' },
	})
}

const CONTROL_HTML = `<!doctype html>
<html lang="en"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<title>Chat Stick control</title><style>
:root{color-scheme:dark;font:16px system-ui,sans-serif;background:#09090b;color:#fafafa}body{max-width:760px;margin:0 auto;padding:32px 18px}h1{font-size:clamp(2rem,7vw,4rem);margin:.2em 0}p{color:#a1a1aa}label{display:grid;gap:6px;margin:14px 0}input,textarea,button{font:inherit;color:inherit;background:#18181b;border:1px solid #3f3f46;border-radius:10px;padding:12px}textarea{min-height:190px;resize:vertical}button{background:#fafafa;color:#09090b;font-weight:700;cursor:pointer}.row{display:grid;grid-template-columns:1fr 1fr;gap:12px}.card{border:1px solid #27272a;border-radius:16px;padding:18px;margin:20px 0}.status{white-space:pre-wrap;color:#a7f3d0}@media(max-width:560px){.row{grid-template-columns:1fr}}
</style></head><body><h1>Chat Stick</h1><p>Durable controls for the Waveshare stick. Your admin token stays in this browser.</p>
<div class="card"><div class="row"><label>Device ID<input id="device" value="waveshare-amoled18-live"></label><label>Admin token<input id="token" type="password" autocomplete="off"></label></div></div>
<div class="card"><h2>Text file</h2><label>Path<input id="path" value="user-instructions.md"></label><label>Contents<textarea id="content" placeholder="How should the stick behave?"></textarea></label><div class="row"><button id="load">Load</button><button id="save">Save durably</button></div></div>
<div class="card"><h2>Binary upload</h2><label>File<input id="upload" type="file"></label><button id="send">Upload durably</button><p id="uploads"></p></div><p class="status" id="status"></p>
<script>
const $=id=>document.getElementById(id), token=$('token'), device=$('device'), status=$('status');token.value=localStorage.chatStickAdminToken||'';token.onchange=()=>localStorage.chatStickAdminToken=token.value;
const api=async(path,init={})=>{status.textContent='Working…';const r=await fetch(path,{...init,headers:{...init.headers,'X-Admin-Token':token.value}}),t=await r.text();let v;try{v=JSON.parse(t)}catch{v={error:t}}if(!r.ok)throw Error(v.error||r.statusText);status.textContent='Done';return v};
$('load').onclick=async()=>{try{const v=await api('/api/files?device_id='+encodeURIComponent(device.value)+'&path='+encodeURIComponent($('path').value));$('content').value=v.content}catch(e){status.textContent=e.message}};
$('save').onclick=async()=>{try{await api('/api/files?device_id='+encodeURIComponent(device.value)+'&path='+encodeURIComponent($('path').value),{method:'PUT',body:$('content').value})}catch(e){status.textContent=e.message}};
const list=async()=>{try{const v=await api('/api/uploads?device_id='+encodeURIComponent(device.value));$('uploads').textContent=v.files.length?v.files.map(f=>f.name+' · '+f.size+' bytes').join('\n'):'No uploads yet'}catch(e){status.textContent=e.message}};
$('send').onclick=async()=>{const f=$('upload').files[0];if(!f)return;try{await api('/api/uploads?device_id='+encodeURIComponent(device.value)+'&name='+encodeURIComponent(f.name),{method:'PUT',headers:{'Content-Type':f.type||'application/octet-stream'},body:f});await list()}catch(e){status.textContent=e.message}};if(token.value)list();
</script></body></html>`
