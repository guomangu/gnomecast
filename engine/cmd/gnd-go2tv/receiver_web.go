// SPDX-License-Identifier: GPL-3.0-or-later
package main

import (
	"encoding/json"
	"fmt"
	"html"
	"io"
	"net/http"
	"os"
	"path/filepath"
	"strings"
	"time"

	"github.com/gorilla/websocket"
)

func (r *castReceiver) registerWebRoutes(mux *http.ServeMux) {
	mux.HandleFunc("/", r.handleWebHome)
	mux.HandleFunc("/api/status", r.handleAPIStatus)
	mux.HandleFunc("/api/cast-url", r.handleAPICastURL)
	mux.HandleFunc("/api/upload", r.handleAPIUpload)
	mux.HandleFunc("/api/stop", r.handleAPIStop)
	mux.HandleFunc("/api/live-ws", r.handleAPILiveWS)
}

func (r *castReceiver) handleWebHome(w http.ResponseWriter, req *http.Request) {
	if req.URL.Path != "/" {
		http.NotFound(w, req)
		return
	}
	name := html.EscapeString(r.cfg.Name)
	ipPort := html.EscapeString(fmt.Sprintf("%s:%d", r.ip, r.httpPort))
	rtspURL := ""
	if r.wfdPort > 0 {
		rtspURL = html.EscapeString(fmt.Sprintf("rtsp://%s:%d/wfd1.0", r.ip, r.wfdPort))
	}
	page := fmt.Sprintf(`<!DOCTYPE html>
<html lang="fr">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>%s — Récepteur &amp; Relais</title>
<style>
:root{color-scheme:light dark;--bg:#f6f5f4;--card:#ffffff;--fg:#241f31;--muted:#5e5c64;--accent:#3584e4;--danger:#e01b24;--ok:#2ec27e;--border:#deddda}
@media(prefers-color-scheme:dark){:root{--bg:#1e1e1e;--card:#2a2a2a;--fg:#f6f5f4;--muted:#9a9996;--border:#3d3846}}
*{box-sizing:border-box}
body{margin:0;font-family:system-ui,-apple-system,sans-serif;background:var(--bg);color:var(--fg);padding:16px}
.wrap{max-width:560px;margin:0 auto;display:flex;flex-direction:column;gap:14px}
.card{background:var(--card);border:1px solid var(--border);border-radius:14px;padding:16px}
h1{font-size:1.25rem;margin:0 0 4px}
h2{font-size:1rem;margin:0 0 10px}
.sub{color:var(--muted);font-size:.9rem;margin:0}
.badges{display:flex;flex-wrap:wrap;gap:6px;margin-top:10px}
.badge{font-size:.78rem;padding:4px 9px;border-radius:999px;background:rgba(53,132,228,.14);color:var(--accent);font-weight:600}
.status{display:flex;align-items:center;justify-content:space-between;gap:10px;padding:10px 12px;border-radius:10px;background:rgba(46,194,126,.12);font-size:.9rem}
.status.idle{background:rgba(154,153,150,.14)}
input[type=url],input[type=text],input[type=file]{width:100%%;padding:10px 12px;border-radius:10px;border:1px solid var(--border);background:var(--bg);color:var(--fg);font-size:.95rem;margin-bottom:10px}
button{cursor:pointer;border:0;border-radius:10px;padding:10px 16px;font-weight:600;font-size:.95rem;background:var(--accent);color:#fff}
button.danger{background:var(--danger)}
button.secondary{background:transparent;border:1px solid var(--border);color:var(--fg)}
button:disabled{opacity:.5;cursor:not-allowed}
.row{display:flex;gap:8px;flex-wrap:wrap}
code{font-family:ui-monospace,monospace;font-size:.85rem;background:rgba(127,127,127,.14);padding:2px 6px;border-radius:6px}
#msg{font-size:.88rem;color:var(--muted);min-height:1.2em}
</style>
</head>
<body>
<div class="wrap">
  <div class="card">
    <h1>%s</h1>
    <p class="sub">Récepteur universel · <code>%s</code></p>
    <div class="badges" id="protos"></div>
  </div>

  <div class="card">
    <div class="status idle" id="statusBox">
      <span id="statusText">En attente d'un flux…</span>
      <button class="danger" id="stopBtn" onclick="stopStream()" style="display:none">Arrêter</button>
    </div>
    <p id="relayInfo" class="sub" style="margin-top:8px"></p>
  </div>

  <div class="card">
    <h2>Envoyer une vidéo, photo ou audio</h2>
    <input type="file" id="fileInput" accept="video/*,audio/*,image/*">
    <button onclick="uploadFile()" id="uploadBtn">Diffuser ce fichier</button>
  </div>

  <div class="card">
    <h2>Diffuser une URL média (MP4, HLS, flux)</h2>
    <input type="url" id="urlInput" placeholder="https://exemple.com/video.mp4">
    <input type="text" id="titleInput" placeholder="Titre (facultatif)">
    <button onclick="castURL()">Diffuser l'URL</button>
  </div>

  <div class="card">
    <h2>Partager l'écran / la caméra (direct)</h2>
    <div class="row">
      <button onclick="startLive(true)" id="screenBtn">Partager l'écran</button>
      <button class="secondary" onclick="startLive(false)" id="camBtn">Partager la caméra</button>
      <button class="danger" onclick="stopLive()" id="stopLiveBtn" style="display:none">Arrêter le direct</button>
    </div>
  </div>

  <div class="card">
    <h2>Connexion native (même réseau Wi-Fi)</h2>
    <p class="sub">Sélectionnez <strong>%s</strong> dans AirPlay (iPhone/Mac), Google Cast (Android/Chrome), DLNA ou Miracast.</p>
    %s
    <p id="msg"></p>
  </div>
</div>
<script>
let liveWS = null, liveRec = null, liveStream = null;
function setMsg(t){ document.getElementById('msg').textContent = t; }
async function refreshStatus(){
  try{
    const r = await fetch('/api/status');
    const d = await r.json();
    const box = document.getElementById('statusBox');
    const txt = document.getElementById('statusText');
    const stop = document.getElementById('stopBtn');
    const rel = document.getElementById('relayInfo');
    const protos = document.getElementById('protos');
    protos.innerHTML = (d.protocols||[]).map(p => '<span class="badge">'+p.toUpperCase()+'</span>').join('');
    if(d.stream_id){
      box.classList.remove('idle');
      txt.textContent = 'Réception ('+d.stream_protocol+'): ' + (d.stream_title||'Flux actif');
      stop.style.display = '';
    } else {
      box.classList.add('idle');
      txt.textContent = 'En attente d\'un flux…';
      stop.style.display = 'none';
    }
    if(d.relay_target){
      rel.textContent = 'Relais vers ' + d.relay_target + ' (' + (d.relay_state||'idle') + ')';
    } else {
      rel.textContent = 'Choisissez une cible dans Gnomecast pour relayer automatiquement.';
    }
  }catch(e){}
}
async function castURL(){
  const u = document.getElementById('urlInput').value.trim();
  const t = document.getElementById('titleInput').value.trim();
  if(!u) return;
  setMsg('Envoi de l\'URL…');
  const r = await fetch('/api/cast-url', {method:'POST', headers:{'Content-Type':'application/json'}, body:JSON.stringify({url:u,title:t})});
  setMsg(r.ok ? 'Diffusion lancée !' : 'Échec de l\'envoi');
  refreshStatus();
}
async function uploadFile(){
  const inp = document.getElementById('fileInput');
  if(!inp.files || !inp.files[0]) return;
  const f = inp.files[0];
  const btn = document.getElementById('uploadBtn');
  btn.disabled = true;
  setMsg('Transfert de ' + f.name + '…');
  try{
    const r = await fetch('/api/upload?name='+encodeURIComponent(f.name), {
      method:'POST', headers:{'Content-Type': f.type || 'application/octet-stream'}, body: f
    });
    setMsg(r.ok ? 'Fichier transmis et en cours de diffusion !' : 'Échec du transfert');
  } finally { btn.disabled = false; refreshStatus(); }
}
async function stopStream(){
  await fetch('/api/stop', {method:'POST'});
  stopLive();
  refreshStatus();
}
async function startLive(screen){
  try{
    liveStream = screen
      ? await navigator.mediaDevices.getDisplayMedia({video:true, audio:true})
      : await navigator.mediaDevices.getUserMedia({video:true, audio:true});
    const proto = location.protocol === 'https:' ? 'wss://' : 'ws://';
    liveWS = new WebSocket(proto + location.host + '/api/live-ws?title=' + encodeURIComponent(screen ? 'Écran Web' : 'Caméra Web'));
    liveWS.binaryType = 'arraybuffer';
    liveWS.onopen = () => {
      const mime = MediaRecorder.isTypeSupported('video/webm;codecs=vp8,opus') ? 'video/webm;codecs=vp8,opus' : 'video/webm';
      liveRec = new MediaRecorder(liveStream, {mimeType: mime, videoBitsPerSecond: 2500000});
      liveRec.ondataavailable = (ev) => {
        if(ev.data && ev.data.size > 0 && liveWS && liveWS.readyState === 1){
          ev.data.arrayBuffer().then(buf => liveWS.send(buf));
        }
      };
      liveRec.start(250);
      document.getElementById('stopLiveBtn').style.display = '';
      setMsg('Direct en cours…');
      refreshStatus();
    };
    liveStream.getVideoTracks()[0].onended = () => stopLive();
  } catch(e){ setMsg('Capture refusée ou indisponible dans ce navigateur.'); }
}
function stopLive(){
  if(liveRec){ try{ liveRec.stop(); }catch(e){} liveRec = null; }
  if(liveWS){ try{ liveWS.close(); }catch(e){} liveWS = null; }
  if(liveStream){ liveStream.getTracks().forEach(t=>t.stop()); liveStream = null; }
  document.getElementById('stopLiveBtn').style.display = 'none';
}
refreshStatus();
setInterval(refreshStatus, 2500);
</script>
</body>
</html>`, name, name, ipPort, name, func() string {
		if rtspURL != "" {
			return fmt.Sprintf(`<p class="sub" style="margin-top:6px">RTSP / Miracast : <code>%s</code></p>`, rtspURL)
		}
		return ""
	}())

	w.Header().Set("Content-Type", "text/html; charset=utf-8")
	_, _ = io.WriteString(w, page)
}

func (r *castReceiver) handleAPIStatus(w http.ResponseWriter, req *http.Request) {
	r.mu.Lock()
	var streams []map[string]any
	var latest *incomingStream
	for _, s := range r.streams {
		if s.ID == r.latestStream || latest == nil {
			latest = s
		}
		streams = append(streams, map[string]any{
			"id":       s.ID,
			"protocol": s.Protocol,
			"title":    s.Title,
			"sender":   s.Sender,
			"live":     s.Live,
		})
	}
	var relays []map[string]any
	var relaySummary []string
	for _, ar := range r.relays {
		relays = append(relays, map[string]any{
			"id":          ar.id,
			"stream_id":   ar.streamID,
			"target_name": ar.targetName,
			"protocol":    ar.protocol,
			"state":       ar.state,
		})
		relaySummary = append(relaySummary, ar.targetName)
	}
	r.mu.Unlock()

	ifaceName := ""
	if r.iface != nil {
		ifaceName = r.iface.Name
	}
	resp := map[string]any{
		"name":          r.cfg.Name,
		"interface":     ifaceName,
		"ip":            r.ip,
		"port":          r.httpPort,
		"cast_port":     r.castPort,
		"miracast_port": r.wfdPort,
		"mice_port":     r.micePort,
		"web_url":       r.webURL,
		"protocols":     r.protocolsList(),
		"streams":       streams,
		"relays":        relays,
		"relay_target":  strings.Join(relaySummary, ", "),
		"relay_state": func() string {
			if len(relays) > 0 {
				return "relaying"
			}
			return "idle"
		}(),
	}
	if latest != nil {
		resp["stream_id"] = latest.ID
		resp["stream_protocol"] = latest.Protocol
		resp["stream_title"] = latest.Title
		resp["stream_sender"] = latest.Sender
		resp["stream_live"] = latest.Live
	}
	w.Header().Set("Content-Type", "application/json")
	_ = json.NewEncoder(w).Encode(resp)
}

func (r *castReceiver) handleAPICastURL(w http.ResponseWriter, req *http.Request) {
	if req.Method != http.MethodPost {
		w.WriteHeader(http.StatusMethodNotAllowed)
		return
	}
	var payload struct {
		URL   string `json:"url"`
		Title string `json:"title"`
	}
	if err := json.NewDecoder(io.LimitReader(req.Body, 16*1024)).Decode(&payload); err != nil {
		http.Error(w, "invalid json", http.StatusBadRequest)
		return
	}
	rawURL := strings.TrimSpace(payload.URL)
	if !strings.HasPrefix(rawURL, "http://") && !strings.HasPrefix(rawURL, "https://") && !strings.HasPrefix(rawURL, "rtsp://") {
		http.Error(w, "unsupported URL scheme", http.StatusBadRequest)
		return
	}
	title := strings.TrimSpace(payload.Title)
	if title == "" {
		title = titleFromURL(rawURL, "Web Cast")
	}
	ctype := guessMediaContentType(rawURL, "video/mp4")
	live := strings.Contains(strings.ToLower(rawURL), ".m3u8") || strings.HasPrefix(rawURL, "rtsp://")
	stream := &incomingStream{
		ID:          randomStreamID(),
		Protocol:    "web",
		Kind:        "url",
		Title:       title,
		Sender:      senderHost(req),
		SourceURL:   rawURL,
		ContentType: ctype,
		Live:        live,
		CreatedAt:   time.Now(),
	}
	r.emitLog("web", fmt.Sprintf("URL Web reçue depuis %s: %s", senderHost(req), title))
	r.setIncomingStream(stream)
	w.Header().Set("Content-Type", "application/json")
	_, _ = io.WriteString(w, `{"ok":true}`)
}

func (r *castReceiver) handleAPIUpload(w http.ResponseWriter, req *http.Request) {
	if req.Method != http.MethodPost && req.Method != http.MethodPut {
		w.WriteHeader(http.StatusMethodNotAllowed)
		return
	}
	name := filepath.Base(strings.TrimSpace(req.URL.Query().Get("name")))
	if name == "" || name == "." || name == "/" {
		name = "media.mp4"
	}
	ext := filepath.Ext(name)
	if ext == "" || len(ext) > 10 {
		ext = ".bin"
	}
	tmp, err := os.CreateTemp("", "gnomecast-web-*"+ext)
	if err != nil {
		http.Error(w, "storage error", http.StatusInternalServerError)
		return
	}
	path := tmp.Name()
	const maxUpload = 2 << 30 // 2 GiB cap
	n, err := io.Copy(tmp, io.LimitReader(req.Body, maxUpload))
	closeErr := tmp.Close()
	if err != nil || closeErr != nil || n == 0 {
		_ = os.Remove(path)
		http.Error(w, "upload failed", http.StatusBadRequest)
		return
	}
	ctype := req.Header.Get("Content-Type")
	if ctype == "" || ctype == "application/octet-stream" {
		ctype = guessMediaContentType(name, "video/mp4")
	}
	kind := "file"
	if strings.HasPrefix(ctype, "image/") {
		kind = "photo"
	}
	stream := &incomingStream{
		ID:          randomStreamID(),
		Protocol:    "web",
		Kind:        kind,
		Title:       name,
		Sender:      senderHost(req),
		FilePath:    path,
		ContentType: ctype,
		Live:        false,
		CreatedAt:   time.Now(),
		cleanup:     func() { _ = os.Remove(path) },
	}
	r.emitLog("web", fmt.Sprintf("Fichier Web reçu depuis %s: %s", senderHost(req), name))
	r.setIncomingStream(stream)
	w.Header().Set("Content-Type", "application/json")
	_, _ = io.WriteString(w, `{"ok":true}`)
}

func (r *castReceiver) handleAPIStop(w http.ResponseWriter, req *http.Request) {
	if req.Method != http.MethodPost {
		w.WriteHeader(http.StatusMethodNotAllowed)
		return
	}
	var latest *incomingStream
	for _, st := range r.listStreams() {
		if st.Protocol == "web" && st.Sender == senderHost(req) && (latest == nil || st.CreatedAt.After(latest.CreatedAt)) {
			latest = st
		}
	}
	if latest != nil {
		r.clearIncomingStream(latest.ID, "sender_stopped")
	}
	w.Header().Set("Content-Type", "application/json")
	_, _ = io.WriteString(w, `{"ok":true}`)
}

var liveWSUpgrader = websocket.Upgrader{}

func (r *castReceiver) handleAPILiveWS(w http.ResponseWriter, req *http.Request) {
	conn, err := liveWSUpgrader.Upgrade(w, req, nil)
	if err != nil {
		return
	}
	defer conn.Close()

	title := strings.TrimSpace(req.URL.Query().Get("title"))
	if title == "" {
		title = "Web Live"
	}
	conn.SetReadLimit(16 << 20)
	hub := newLiveBroadcaster()
	stream := &incomingStream{
		ID:          randomStreamID(),
		Protocol:    "web",
		Kind:        "live",
		Title:       title,
		Sender:      senderHost(req),
		ContentType: "video/webm",
		Live:        true,
		CreatedAt:   time.Now(),
		liveHub:     hub,
		cleanup:     func() { conn.Close() },
	}
	r.emitLog("web", fmt.Sprintf("Direct Web démarré depuis %s: %s", senderHost(req), title))
	r.setIncomingStream(stream)
	defer r.clearIncomingStream(stream.ID, "disconnected")

	for {
		mt, data, err := conn.ReadMessage()
		if err != nil {
			return
		}
		if mt == websocket.BinaryMessage && len(data) > 0 {
			_, _ = hub.Write(data)
		}
	}
}
