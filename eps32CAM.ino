// revisi4
#include "esp_camera.h"
#include <WiFi.h>
#include <WiFiManager.h>
#include <Preferences.h>
#include <ESPmDNS.h>
#include "esp_wifi.h"
#include "esp_http_server.h"
#include "esp_timer.h"
#include "esp_system.h"
#include "lwip/sockets.h"

// 1. PENGATURAN WI-FI MANAGER & LINK DOMAIN LOKAL (mDNS)
const char *CAM_AP_NAME = "AKSARA-CAM-AP";  // Hotspot portal WiFiManager setiap reset

// Nama link lokal (cukup buka: http://aksara.local di browser)
const char *CAM_HOSTNAME = "aksara";

// Opsional: Jika nanti ingin IP statis agar tidak berubah-ubah,
// hapus tanda komentar /* ... */ di bawah dan sesuaikan subnet router Anda.
/*
IPAddress local_IP(192, 168, 1, 50);
IPAddress gateway(192, 168, 1, 1);
IPAddress subnet(255, 255, 255, 0);
*/

// 2. PIN MAPPING BOARD ESP32-CAM AI-THINKER
#define CAM_PIN_PWDN 32
#define CAM_PIN_RESET -1
#define CAM_PIN_XCLK 0
#define CAM_PIN_SIOD 26
#define CAM_PIN_SIOC 27
#define CAM_PIN_D7 35
#define CAM_PIN_D6 34
#define CAM_PIN_D5 39
#define CAM_PIN_D4 36
#define CAM_PIN_D3 21
#define CAM_PIN_D2 19
#define CAM_PIN_D1 18
#define CAM_PIN_D0 5
#define CAM_PIN_VSYNC 25
#define CAM_PIN_HREF 23
#define CAM_PIN_PCLK 22
#define LED_FLASH_PIN 4
#define STATUS_LED_PIN 33  // LED merah kecil di belakang AI-Thinker (active LOW)

static const char *STREAM_BOUNDARY = "aksaracamframe";
httpd_handle_t httpServer = NULL;
volatile int activeWsSock = -1;
volatile bool mjpegTaskRunning = false;
volatile float statFps = 0.0f;
volatile float statKb = 0.0f;
bool psramActive = false;
bool manualFlashOn = false;
String savedSsid = "";
String savedPass = "";
IPAddress lastConnectedIp(0, 0, 0, 0);
bool wifiWasConnected = false;
unsigned long wifiLostSinceMs = 0;
unsigned long lastReconnectAttemptMs = 0;
unsigned long lastDisconnectFlashMs = 0;
volatile uint8_t wifiDisconnectReason = 0;

// 3. HALAMAN WEB MINIMALIS UNTUK HP LANDSCAPE
static const char FPV_PAGE[] PROGMEM = R"rawliteral(
<!DOCTYPE html>
<html lang="id">
<head>
<meta charset="UTF-8">
<meta name="viewport" content="width=device-width,initial-scale=1.0,maximum-scale=1.0,user-scalable=no">
<title>aksara Cam FPV</title>
<style>
  * { box-sizing: border-box; margin: 0; padding: 0; }
  body {
    background: #0b0e14; color: #f1f5f9;
    font-family: system-ui, -apple-system, sans-serif;
    height: 100vh; width: 100vw; overflow: hidden;
    display: flex; align-items: center; justify-content: center;
  }
  #viewer, #canvasView {
    width: 100%; height: 100%; object-fit: contain;
    background: #000; display: block;
  }
  #viewer { display: none; }
  .hud-top {
    position: fixed; top: 10px; left: 12px;
    max-width: calc(100vw - 88px);
    overflow: hidden; white-space: nowrap; text-overflow: ellipsis;
    background: rgba(15, 23, 42, 0.86);
    padding: 6px 12px; border-radius: 20px; font-size: 12px;
    display: flex; align-items: center; gap: 8px;
    border: 1px solid rgba(255,255,255,0.14);
  }
  .dot {
    width: 9px; height: 9px; border-radius: 50%; background: #22c55e;
  }
  .dot.warn { background: #f59e0b; }
  .dot.off { background: #ef4444; }
  .hud-bar {
    position: fixed; bottom: 12px; left: 50%; transform: translateX(-50%);
    background: rgba(15, 23, 42, 0.88);
    padding: 8px 10px; border-radius: 14px;
    display: flex; flex-wrap: wrap; gap: 6px; justify-content: center;
    border: 1px solid rgba(255,255,255,0.16);
    max-width: 96vw;
  }
  button, select {
    background: #1e293b; color: #f8fafc;
    border: 1px solid #334155; border-radius: 8px;
    padding: 7px 11px; font-size: 12px; font-weight: 600;
    cursor: pointer;
  }
  button.on { background: #2563eb; border-color: #60a5fa; }
  button:active { transform: scale(0.96); }
  .hide { opacity: 0; pointer-events: none; transition: opacity 0.25s; }
  .toggle-hud {
    position: fixed; top: 10px; right: 12px; z-index: 20;
    background: rgba(15, 23, 42, 0.86);
  }
  .lost-banner {
    position: fixed; top: 50%; left: 50%; transform: translate(-50%, -50%);
    background: rgba(127, 29, 29, 0.92); color: #fee2e2;
    border: 1.5px solid #ef4444; border-radius: 12px;
    padding: 12px 18px; font-size: 13px; font-weight: 700;
    text-align: center; z-index: 25; display: none;
  }
  .lost-banner.show { display: block; }
</style>
</head>
<body>
  <canvas id="canvasView"></canvas>
  <img id="viewer" alt="Memuat kamera...">

  <div class="lost-banner" id="lostBanner">KONEKSI TERPUTUS — MENYAMBUNG ULANG...</div>

  <div class="hud-top" id="hudTop">
    <span class="dot off" id="stDot"></span>
    <span id="stTxt">Menghubungkan...</span>
    <span id="stStat" style="color:#94a3b8;font-variant-numeric:tabular-nums;"></span>
  </div>

  <button class="toggle-hud" onclick="toggleHud()">Menu</button>

  <div class="hud-bar" id="hudBar">
    <select id="modeSel" onchange="switchMode(this.value)">
      <option value="pull2" selected>Mode: Smooth Pipeline (2x)</option>
      <option value="pull1">Mode: Direct 1x Low-Latency</option>
      <option value="pull4">Mode: Turbo Router (4x Batch)</option>
      <option value="mjpeg">Mode: MJPEG Async (Native)</option>
    </select>
    <select id="resSel" onchange="sendCmd('res', this.value)">
      <option value="0" selected>Ngebut (QVGA 320x240)</option>
      <option value="1">Smooth (CIF 400x296)</option>
      <option value="2">Jelas (VGA 640x480)</option>
      <option value="3">Tajam (SVGA 800x600)</option>
    </select>
    <select id="qualSel" onchange="sendCmd('qual', this.value)">
      <option value="10">Kualitas: Tajam (10)</option>
      <option value="12" selected>Kualitas: Seimbang (12)</option>
      <option value="15">Kualitas: Lancar (15)</option>
      <option value="18">Kualitas: Ringan (18)</option>
      <option value="22">Kualitas: Super Ringan (22)</option>
    </select>
    <button id="btnFlip" onclick="tog('vflip', 'btnFlip')">Flip 180°</button>
    <button id="btnMir" onclick="tog('hmirror', 'btnMir')">Mirror</button>
    <button id="btnFlash" onclick="tog('flash', 'btnFlash')">Flash</button>
    <button onclick="goFull()">Fullscreen</button>
  </div>

<script>
  const canvas = document.getElementById('canvasView');
  const ctx = canvas.getContext('2d');
  const img = document.getElementById('viewer');
  const dot = document.getElementById('stDot');
  const txt = document.getElementById('stTxt');
  const statEl = document.getElementById('stStat');
  const lostBanner = document.getElementById('lostBanner');
  let videoHost = window.location.hostname;
  let camIp = '';
  let wsFailCount = 0;
  let statsFailCount = 0;

  let state = { vflip: 0, hmirror: 0, flash: 0 };
  let activeMode = 'pull2';
  let ws = null;
  let retryTimer = null;
  let lastRssi = '--';
  let psramFlag = 1;
  let lastFrameAt = 0;
  let streamGen = 0;
  let pendingBlob = null;
  let isDecoding = false;
  let isLiveUi = false;

  function setUiOffline(msg, showBanner) {
    isLiveUi = false;
    dot.className = 'dot off';
    txt.textContent = msg;
    if (lostBanner) lostBanner.classList.toggle('show', !!showBanner);
  }

  function setUiWarn(msg) {
    dot.className = 'dot warn';
    txt.textContent = msg;
  }

  function setUiOnline() {
    isLiveUi = true;
    dot.className = 'dot';
    txt.textContent = camIp ? ('LIVE • ' + camIp) : 'LIVE';
    if (lostBanner) lostBanner.classList.remove('show');
  }

  function getStreamUrl() {
    return window.location.protocol + '//' + videoHost + '/video';
  }

  // Mode 1: WebSocket Binary (Continuous Push default / Pipelined Pull 2x-3x)
  function startWsStream() {
    if (activeMode === 'mjpeg') return;
    streamGen++;
    const myGen = streamGen;
    pendingBlob = null;
    isDecoding = false;
    isLiveUi = false;

    if (ws) {
      try { ws.onclose = null; ws.onerror = null; ws.close(); } catch (_) {}
      ws = null;
    }
    dot.className = 'dot warn';
    txt.textContent = 'Menghubungkan...';

    let drawFrames = 0;
    let rxFrames = 0;
    let skippedFrames = 0;
    let fpsStart = performance.now();
    let drawFps = 0;
    let rxFps = 0;
    let skipShown = 0;
    let prevFrameAt = 0;
    let lastHudMs = 0;
    let lastSizeKb = 0;
    let latestDt = 0;
    let credits = 0;
    const targetCredits = (activeMode === 'pull4') ? 4 : ((activeMode === 'pull2') ? 2 : 1);
    lastFrameAt = performance.now();

    async function pumpRender() {
      if (isDecoding) return;
      isDecoding = true;
      while (pendingBlob && myGen === streamGen && activeMode !== 'mjpeg') {
        const blob = pendingBlob;
        pendingBlob = null;
        try {
          const bmp = await createImageBitmap(blob);
          if (myGen !== streamGen || activeMode === 'mjpeg') {
            bmp.close();
            break;
          }
          if (canvas.width !== bmp.width || canvas.height !== bmp.height) {
            canvas.width = bmp.width;
            canvas.height = bmp.height;
          }
          ctx.drawImage(bmp, 0, 0);
          bmp.close();

          drawFrames++;
          const now = performance.now();
          if (!isLiveUi || (lostBanner && lostBanner.classList.contains('show'))) {
            setUiOnline();
          }
          maybeUpdateHud(now);
        } catch (_) {}
      }
      isDecoding = false;
    }

    function maybeUpdateHud(now) {
      const elapsed = now - fpsStart;
      if (elapsed >= 1000) {
        drawFps = (drawFrames * 1000) / elapsed;
        rxFps = (rxFrames * 1000) / elapsed;
        skipShown = skippedFrames;
        drawFrames = 0;
        rxFrames = 0;
        skippedFrames = 0;
        fpsStart = now;
      }
      if (now - lastHudMs >= 400) {
        lastHudMs = now;
        const skipTxt = skipShown > 0 ? ` (${rxFps.toFixed(1)} rx, ${skipShown} skip)` : '';
        statEl.textContent = `| ${drawFps.toFixed(1)} FPS${skipTxt} | ${latestDt} ms | ${lastSizeKb.toFixed(1)} KB | ${lastRssi} dBm` + (psramFlag ? '' : ' | NO PSRAM!');
      }
    }

    ws = new WebSocket('ws://' + videoHost + '/ws');
    ws.binaryType = 'blob';

    ws.onopen = () => {
      if (myGen !== streamGen || activeMode === 'mjpeg') { ws.close(); return; }
      prevFrameAt = 0;
      lastFrameAt = performance.now();
      credits = targetCredits;
      ws.send(String(targetCredits));
    };

    ws.onmessage = (ev) => {
      if (myGen !== streamGen || activeMode === 'mjpeg') return;
      const now = performance.now();
      wsFailCount = 0;
      statsFailCount = 0;

      if (typeof ev.data === 'string') {
        try {
          const st = JSON.parse(ev.data);
          if (st.r !== undefined) lastRssi = st.r;
          if (st.p !== undefined) psramFlag = st.p;
          if (st.miss) {
            credits = Math.max(0, credits - 1);
            if (credits < targetCredits && ws && ws.readyState === WebSocket.OPEN) {
              const need = targetCredits - credits;
              credits += need;
              ws.send(String(need));
            }
          }
        } catch (_) {}
        return;
      }

      // Hanya frame video binary nyata yang memperbarui lastFrameAt (watchdog jujur)
      lastFrameAt = now;
      rxFrames++;
      latestDt = prevFrameAt ? Math.round(now - prevFrameAt) : 0;
      prevFrameAt = now;
      lastSizeKb = ev.data.size / 1024;

      credits = Math.max(0, credits - 1);
      if (credits < targetCredits && ws && ws.readyState === WebSocket.OPEN) {
        credits++;
        ws.send('1');
      }

      if (pendingBlob) {
        skippedFrames++;
      }
      pendingBlob = ev.data;
      if (!isDecoding) {
        pumpRender();
      }
    };

    ws.onerror = () => {
      if (myGen !== streamGen) return;
      setUiWarn('Sinyal goyang, menyambung...');
    };

    ws.onclose = () => {
      if (myGen !== streamGen || activeMode === 'mjpeg') return;
      wsFailCount++;
      if (wsFailCount >= 2 && camIp && videoHost !== camIp) {
        videoHost = camIp;
      }
      setUiOffline('Terputus / Reconnect...', wsFailCount >= 2);
      const backoffMs = wsFailCount <= 1 ? 600 : (wsFailCount === 2 ? 1200 : 2000);
      clearTimeout(retryTimer);
      retryTimer = setTimeout(startWsStream, backoffMs);
    };
  }

  // Watchdog khusus memantau frame video nyata (bukan heartbeat JSON)
  setInterval(() => {
    if (activeMode !== 'mjpeg' && ws) {
      const silentFrameMs = performance.now() - lastFrameAt;
      if (ws.readyState === WebSocket.OPEN) {
        if (silentFrameMs > 2800 && silentFrameMs <= 5000) {
          setUiWarn('Menunggu frame...');
          try { ws.send('1'); } catch (_) {}
        } else if (silentFrameMs > 5000) {
          wsFailCount++;
          setUiOffline('Stream Macet — Menyambung ulang...', true);
          try { ws.close(); } catch (_) {}
        }
      } else if (ws.readyState === WebSocket.CONNECTING && silentFrameMs > 5000) {
        wsFailCount++;
        setUiOffline('Timeout — Menyambung ulang...', wsFailCount >= 2);
        try { ws.close(); } catch (_) {}
      }
    }
  }, 1000);

  // Mode 2: MJPEG Stream klasik (decode native browser)
  function startMjpeg() {
    setUiOffline('Menghubungkan MJPEG...', false);
    img.src = getStreamUrl() + '?t=' + Date.now();
  }

  img.onload = () => {
    if (activeMode !== 'mjpeg') return;
    setUiOnline();
  };

  img.onerror = () => {
    if (activeMode !== 'mjpeg') return;
    setUiOffline('Terputus / Reconnect...', true);
    clearTimeout(retryTimer);
    retryTimer = setTimeout(startMjpeg, 800);
  };

  function switchMode(m) {
    activeMode = m;
    try { localStorage.setItem('aksaracam_mode', m); } catch (_) {}
    clearTimeout(retryTimer);
    if (m !== 'mjpeg') {
      img.src = '';
      img.style.display = 'none';
      canvas.style.display = 'block';
      startWsStream();
    } else {
      streamGen++;
      pendingBlob = null;
      if (ws) {
        try { ws.onclose = null; ws.close(); } catch (_) {}
        ws = null;
      }
      canvas.style.display = 'none';
      img.style.display = 'block';
      startMjpeg();
    }
  }

  function fetchStats() {
    // Polling /stats port 80 hanya dipakai saat mode MJPEG agar tidak membebani socket saat mode WS
    if (activeMode !== 'mjpeg') {
      return;
    }
    const statsUrl = camIp ? ('http://' + camIp + '/stats') : '/stats';
    const ac = new AbortController();
    const t = setTimeout(() => ac.abort(), 2400);
    fetch(statsUrl, { signal: ac.signal, cache: 'no-store' })
      .then(r => { clearTimeout(t); return r.json(); })
      .then(d => {
        statsFailCount = 0;
        lastRssi = d.rssi;
        psramFlag = d.psram;
        if (d.ip) {
          camIp = d.ip;
          videoHost = d.ip;
        }
        if (lostBanner && lostBanner.classList.contains('show')) {
          startMjpeg();
        }
        setUiOnline();
        statEl.textContent = `| ${d.fps.toFixed(1)} FPS | ${d.kb.toFixed(1)} KB | ${d.rssi} dBm` + (d.psram ? '' : ' | NO PSRAM!');
      })
      .catch(() => {
        clearTimeout(t);
        statsFailCount++;
        if (statsFailCount >= 2) {
          setUiOffline('ESP32-CAM Terputus!', true);
        } else {
          setUiWarn('Koneksi melambat...');
        }
      });
  }
  setInterval(fetchStats, 3000);

  function sendCmd(k, v) {
    if (k === 'res' || k === 'qual' || k === 'vflip' || k === 'hmirror') {
      try { localStorage.setItem('aksaracam_' + k, String(v)); } catch (_) {}
    }
    const base = camIp ? ('http://' + camIp) : '';
    fetch(base + '/cmd?var=' + k + '&val=' + v).catch(() => {});
  }

  function tog(key, btnId) {
    state[key] = state[key] ? 0 : 1;
    document.getElementById(btnId).classList.toggle('on', state[key] === 1);
    sendCmd(key, state[key]);
  }

  function restorePrefs() {
    try {
      const md = localStorage.getItem('aksaracam_mode');
      if (md === 'pull1' || md === 'pull2' || md === 'pull4' || md === 'mjpeg') {
        activeMode = md;
      }
      document.getElementById('modeSel').value = activeMode;
      const r = localStorage.getItem('aksaracam_res');
      const q = localStorage.getItem('aksaracam_qual');
      const f = localStorage.getItem('aksaracam_vflip');
      const m = localStorage.getItem('aksaracam_hmirror');
      if (r !== null && r !== '0') {
        document.getElementById('resSel').value = r;
        sendCmd('res', r);
      }
      if (q !== null && q !== '12') {
        document.getElementById('qualSel').value = q;
        sendCmd('qual', q);
      }
      if (f === '1') {
        state.vflip = 1;
        document.getElementById('btnFlip').classList.add('on');
        sendCmd('vflip', 1);
      }
      if (m === '1') {
        state.hmirror = 1;
        document.getElementById('btnMir').classList.add('on');
        sendCmd('hmirror', 1);
      }
    } catch (_) {}
  }

  function toggleHud() {
    document.getElementById('hudBar').classList.toggle('hide');
    document.getElementById('hudTop').classList.toggle('hide');
  }

  function goFull() {
    const el = document.documentElement;
    if (!document.fullscreenElement) {
      if (el.requestFullscreen) el.requestFullscreen();
      else if (el.webkitRequestFullscreen) el.webkitRequestFullscreen();
    } else {
      if (document.exitFullscreen) document.exitFullscreen();
    }
  }

  async function initConnection() {
    try {
      const ac = new AbortController();
      const t = setTimeout(() => ac.abort(), 1200);
      const r = await fetch('/stats', { signal: ac.signal, cache: 'no-store' });
      clearTimeout(t);
      const d = await r.json();
      lastRssi = d.rssi;
      psramFlag = d.psram;
      if (d.ip) {
        camIp = d.ip;
        videoHost = d.ip;
      }
    } catch (_) {}
    if (activeMode === 'mjpeg') {
      switchMode('mjpeg');
    } else {
      startWsStream();
    }
  }

  restorePrefs();
  initConnection();
</script>
</body>
</html>
)rawliteral";

// 4. OPTIMASI SOCKET TCP (LOW LATENCY & TIMEOUT CEPAT)
static esp_err_t onSocketOpen(httpd_handle_t hd, int sockfd) {
  int nodelay = 1;
  setsockopt(sockfd, IPPROTO_TCP, TCP_NODELAY, &nodelay, sizeof(nodelay));

  struct timeval tv;
  tv.tv_sec = 2;
  tv.tv_usec = 0;
  setsockopt(sockfd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
  return ESP_OK;
}

// 5. HANDLER VIDEO STREAMING (PORT 80 TUNGGAL - BEBAS ENFILE)
static void onServerSocketClose(httpd_handle_t hd, int sockfd) {
  (void)hd;
  if (sockfd == activeWsSock) {
    activeWsSock = -1;
  }
}

// Mode 1A: WebSocket Stream (/ws) - Pipelined Pull ('1'..'4') terhindar dari TCP bloat
static esp_err_t wsHandler(httpd_req_t *req) {
  int curSock = httpd_req_to_sockfd(req);
  if (req->method == HTTP_GET) {
    if (activeWsSock >= 0 && activeWsSock != curSock) {
      httpd_sess_trigger_close(req->handle, activeWsSock);
    }
    activeWsSock = curSock;
    return ESP_OK;
  }

  uint8_t rxBuf[16] = { 0 };
  httpd_ws_frame_t wsRx;
  memset(&wsRx, 0, sizeof(httpd_ws_frame_t));
  wsRx.payload = rxBuf;
  esp_err_t ret = httpd_ws_recv_frame(req, &wsRx, sizeof(rxBuf));
  if (ret != ESP_OK) {
    if (activeWsSock == curSock) activeWsSock = -1;
    return ret;
  }
  if (wsRx.type == HTTPD_WS_TYPE_CLOSE) {
    if (activeWsSock == curSock) activeWsSock = -1;
    return ESP_OK;
  }
  if (wsRx.type == HTTPD_WS_TYPE_PING) {
    httpd_ws_frame_t pongTx;
    memset(&pongTx, 0, sizeof(httpd_ws_frame_t));
    pongTx.type = HTTPD_WS_TYPE_PONG;
    pongTx.payload = wsRx.payload;
    pongTx.len = wsRx.len;
    return httpd_ws_send_frame(req, &pongTx);
  }
  if (wsRx.type != HTTPD_WS_TYPE_TEXT && wsRx.type != HTTPD_WS_TYPE_BINARY) {
    return ESP_OK;
  }

  // Heartbeat '0': balas status JSON ringan
  if (wsRx.len > 0 && rxBuf[0] == '0') {
    char stJson[48];
    int stLen = snprintf(stJson, sizeof(stJson), "{\"r\":%d,\"p\":%d}", WiFi.RSSI(), psramActive ? 1 : 0);
    httpd_ws_frame_t stTx;
    memset(&stTx, 0, sizeof(httpd_ws_frame_t));
    stTx.type = HTTPD_WS_TYPE_TEXT;
    stTx.payload = (uint8_t *)stJson;
    stTx.len = stLen;
    return httpd_ws_send_frame(req, &stTx);
  }

  // Mode Pull tersinkron (1..4 frame 1:1 sesuai kredit browser)
  int batch = 1;
  if (wsRx.len > 0 && rxBuf[0] >= '1' && rxBuf[0] <= '4') {
    batch = rxBuf[0] - '0';
  }

  static uint32_t wsFrames = 0;
  static uint32_t wsBytes = 0;
  static unsigned long wsStatMs = 0;
  if (wsStatMs == 0) wsStatMs = millis();

  for (int i = 0; i < batch; i++) {
    camera_fb_t *fb = NULL;
    for (int retry = 0; retry < 3 && !fb; retry++) {
      fb = esp_camera_fb_get();
      if (!fb) vTaskDelay(pdMS_TO_TICKS(8));
    }
    if (!fb) {
      // Beri tahu browser agar kredit tetap sinkron dan tidak macet menunggu frame
      char missJson[56];
      int missLen = snprintf(missJson, sizeof(missJson), "{\"miss\":1,\"r\":%d,\"p\":%d}", WiFi.RSSI(), psramActive ? 1 : 0);
      httpd_ws_frame_t missTx;
      memset(&missTx, 0, sizeof(httpd_ws_frame_t));
      missTx.type = HTTPD_WS_TYPE_TEXT;
      missTx.payload = (uint8_t *)missJson;
      missTx.len = missLen;
      return httpd_ws_send_frame(req, &missTx);
    }

    httpd_ws_frame_t wsTx;
    memset(&wsTx, 0, sizeof(httpd_ws_frame_t));
    wsTx.type = HTTPD_WS_TYPE_BINARY;
    wsTx.payload = fb->buf;
    wsTx.len = fb->len;

    ret = httpd_ws_send_frame(req, &wsTx);
    size_t frameLen = fb->len;
    esp_camera_fb_return(fb);

    if (ret != ESP_OK) {
      if (activeWsSock == curSock) activeWsSock = -1;
      return ESP_FAIL;
    }

    if (i + 1 < batch) {
      vTaskDelay(1);
    } else {
      taskYIELD();
    }

    wsFrames++;
    wsBytes += frameLen;
    unsigned long now = millis();
    if (now - wsStatMs >= 2000) {
      float sec = (now - wsStatMs) / 1000.0f;
      statFps = wsFrames / sec;
      statKb = (wsBytes / (float)wsFrames) / 1024.0f;
      wsFrames = 0;
      wsBytes = 0;
      wsStatMs = now;

      char stJson[48];
      int stLen = snprintf(stJson, sizeof(stJson), "{\"r\":%d,\"p\":%d}", WiFi.RSSI(), psramActive ? 1 : 0);
      httpd_ws_frame_t stTx;
      memset(&stTx, 0, sizeof(httpd_ws_frame_t));
      stTx.type = HTTPD_WS_TYPE_TEXT;
      stTx.payload = (uint8_t *)stJson;
      stTx.len = stLen;
      if (httpd_ws_send_frame(req, &stTx) != ESP_OK) {
        if (activeWsSock == curSock) activeWsSock = -1;
        return ESP_FAIL;
      }
    }
  }
  return ESP_OK;
}

// Mode 1B: Anti-Delay Pull (/snap) - cadangan HTTP tanpa Serial blocking
static esp_err_t snapHandler(httpd_req_t *req) {
  camera_fb_t *fb = esp_camera_fb_get();
  if (!fb) {
    httpd_resp_send_500(req);
    return ESP_FAIL;
  }

  size_t frameLen = fb->len;
  httpd_resp_set_type(req, "image/jpeg");
  httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");
  httpd_resp_set_hdr(req, "Cache-Control", "no-store, no-cache, must-revalidate");
  esp_err_t res = httpd_resp_send(req, (const char *)fb->buf, fb->len);
  esp_camera_fb_return(fb);

  static uint32_t pullFrames = 0;
  static uint32_t pullBytes = 0;
  static unsigned long pullStatMs = 0;
  if (pullStatMs == 0) pullStatMs = millis();
  pullFrames++;
  pullBytes += frameLen;
  unsigned long now = millis();
  if (now - pullStatMs >= 1500) {
    float sec = (now - pullStatMs) / 1000.0f;
    statFps = pullFrames / sec;
    statKb = (pullBytes / (float)pullFrames) / 1024.0f;
    pullFrames = 0;
    pullBytes = 0;
    pullStatMs = now;
  }
  return res;
}

// Task terpisah untuk MJPEG async agar server Port 80 tidak terblokir while(true)
static void mjpegStreamTask(void *arg) {
  httpd_req_t *req = (httpd_req_t *)arg;

  char contentType[64];
  snprintf(contentType, sizeof(contentType), "multipart/x-mixed-replace;boundary=%s", STREAM_BOUNDARY);
  httpd_resp_set_type(req, contentType);
  httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");
  httpd_resp_set_hdr(req, "X-Framerate", "60");
  httpd_resp_set_hdr(req, "Cache-Control", "no-store, no-cache, must-revalidate");

  esp_err_t res = ESP_OK;
  char partHdr[96];
  uint32_t frameCount = 0;
  uint32_t totalBytes = 0;
  unsigned long lastStatMs = millis();

  while (WiFi.status() == WL_CONNECTED) {
    camera_fb_t *fb = esp_camera_fb_get();
    if (!fb) {
      vTaskDelay(pdMS_TO_TICKS(10));
      continue;
    }

    unsigned long txStart = millis();
    int hdrLen = snprintf(partHdr, sizeof(partHdr),
                          "\r\n--%s\r\nContent-Type: image/jpeg\r\nContent-Length: %u\r\n\r\n",
                          STREAM_BOUNDARY, (unsigned int)fb->len);

    res = httpd_resp_send_chunk(req, partHdr, hdrLen);
    if (res == ESP_OK) {
      res = httpd_resp_send_chunk(req, (const char *)fb->buf, fb->len);
    }

    size_t frameLen = fb->len;
    esp_camera_fb_return(fb);

    if (res != ESP_OK) {
      break;
    }

    if (millis() - txStart > 60) {
      vTaskDelay(pdMS_TO_TICKS(12));
    } else {
      vTaskDelay(pdMS_TO_TICKS(4));
    }

    frameCount++;
    totalBytes += frameLen;
    unsigned long now = millis();
    if (now - lastStatMs >= 1500) {
      float sec = (now - lastStatMs) / 1000.0f;
      statFps = frameCount / sec;
      statKb = (totalBytes / (float)frameCount) / 1024.0f;
      frameCount = 0;
      totalBytes = 0;
      lastStatMs = now;
    }
  }

  statFps = 0.0f;
  httpd_req_async_handler_complete(req);
  mjpegTaskRunning = false;
  vTaskDelete(NULL);
}

// Mode 2: MJPEG Stream (/video) - Async (langsung lepas handler httpd)
static esp_err_t videoStreamHandler(httpd_req_t *req) {
  if (mjpegTaskRunning) {
    httpd_resp_set_status(req, "503 Service Unavailable");
    httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");
    httpd_resp_send(req, "Kamera sedang dipakai stream MJPEG.", HTTPD_RESP_USE_STRLEN);
    return ESP_FAIL;
  }

  httpd_req_t *asyncReq = NULL;
  if (httpd_req_async_handler_begin(req, &asyncReq) != ESP_OK) {
    return ESP_FAIL;
  }

  mjpegTaskRunning = true;
  if (xTaskCreatePinnedToCore(mjpegStreamTask, "mjpeg_tx", 4096, asyncReq, 4, NULL, 1) != pdPASS) {
    mjpegTaskRunning = false;
    httpd_req_async_handler_complete(asyncReq);
    return ESP_FAIL;
  }
  return ESP_OK;
}

// 6. HANDLER HALAMAN WEB & KONTROL KAMERA (PORT 80)
static esp_err_t indexHandler(httpd_req_t *req) {
  httpd_resp_set_type(req, "text/html");
  httpd_resp_set_hdr(req, "Cache-Control", "no-store");
  return httpd_resp_send(req, FPV_PAGE, HTTPD_RESP_USE_STRLEN);
}

static esp_err_t statsHandler(httpd_req_t *req) {
  char json[128];
  String ipStr = WiFi.localIP().toString();
  snprintf(json, sizeof(json), "{\"fps\":%.1f,\"kb\":%.1f,\"rssi\":%d,\"psram\":%d,\"ip\":\"%s\"}",
           statFps, statKb, WiFi.RSSI(), psramActive ? 1 : 0, ipStr.c_str());
  httpd_resp_set_type(req, "application/json");
  httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");
  httpd_resp_set_hdr(req, "Cache-Control", "no-store");
  return httpd_resp_send(req, json, HTTPD_RESP_USE_STRLEN);
}

static esp_err_t cmdHandler(httpd_req_t *req) {
  httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");
  char query[64] = { 0 };
  char varName[16] = { 0 };
  char valStr[16] = { 0 };

  if (httpd_req_get_url_query_len(req) >= sizeof(query)) {
    httpd_resp_send_404(req);
    return ESP_FAIL;
  }

  if (httpd_req_get_url_query_str(req, query, sizeof(query)) == ESP_OK) {
    if (httpd_query_key_value(query, "var", varName, sizeof(varName)) == ESP_OK && httpd_query_key_value(query, "val", valStr, sizeof(valStr)) == ESP_OK) {

      int val = atoi(valStr);
      sensor_t *s = esp_camera_sensor_get();

      if (strcmp(varName, "flash") == 0) {
        manualFlashOn = (val != 0);
        digitalWrite(LED_FLASH_PIN, manualFlashOn ? HIGH : LOW);
      } else if (s != NULL) {
        if (strcmp(varName, "vflip") == 0) {
          s->set_vflip(s, val ? 1 : 0);
        } else if (strcmp(varName, "hmirror") == 0) {
          s->set_hmirror(s, val ? 1 : 0);
        } else if (strcmp(varName, "qual") == 0) {
          if (val >= 10 && val <= 40) {
            s->set_quality(s, val);
          }
        } else if (strcmp(varName, "res") == 0) {
          if (val == 0) {
            s->set_framesize(s, FRAMESIZE_QVGA);
          } else if (val == 1) {
            s->set_framesize(s, FRAMESIZE_CIF);
          } else if (val == 2) {
            s->set_framesize(s, FRAMESIZE_VGA);
          } else if (val == 3) {
            s->set_framesize(s, FRAMESIZE_SVGA);
          }
        }
      }
      httpd_resp_send(req, "OK", HTTPD_RESP_USE_STRLEN);
      return ESP_OK;
    }
  }

  httpd_resp_send_404(req);
  return ESP_FAIL;
}

static esp_err_t faviconHandler(httpd_req_t *req) {
  httpd_resp_set_status(req, "204 No Content");
  return httpd_resp_send(req, NULL, 0);
}

void startServers() {
  // Server tunggal Port 80 untuk UI, kontrol, WebSocket & MJPEG async
  // Menghemat socket LWIP agar tidak pernah muncul error accept (23 / ENFILE)
  httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
  cfg.server_port = 80;
  cfg.ctrl_port = 32768;
  cfg.task_priority = 6;
  cfg.stack_size = 8192;
  cfg.max_open_sockets = 5;
  cfg.recv_wait_timeout = 3;
  cfg.send_wait_timeout = 2;
  cfg.lru_purge_enable = true;
  cfg.open_fn = onSocketOpen;
  cfg.close_fn = onServerSocketClose;

  httpd_uri_t indexUri = { .uri = "/", .method = HTTP_GET, .handler = indexHandler, .user_ctx = NULL };
  httpd_uri_t cmdUri = { .uri = "/cmd", .method = HTTP_GET, .handler = cmdHandler, .user_ctx = NULL };
  httpd_uri_t statsUri = { .uri = "/stats", .method = HTTP_GET, .handler = statsHandler, .user_ctx = NULL };
  httpd_uri_t favUri = { .uri = "/favicon.ico", .method = HTTP_GET, .handler = faviconHandler, .user_ctx = NULL };
  httpd_uri_t wsUri = {
    .uri = "/ws",
    .method = HTTP_GET,
    .handler = wsHandler,
    .user_ctx = NULL,
    .is_websocket = true,
    .handle_ws_control_frames = true,
    .supported_subprotocol = NULL
  };
  httpd_uri_t snapUri = { .uri = "/snap", .method = HTTP_GET, .handler = snapHandler, .user_ctx = NULL };
  httpd_uri_t vidUri = { .uri = "/video", .method = HTTP_GET, .handler = videoStreamHandler, .user_ctx = NULL };

  if (httpServer == NULL && httpd_start(&httpServer, &cfg) == ESP_OK) {
    httpd_register_uri_handler(httpServer, &indexUri);
    httpd_register_uri_handler(httpServer, &cmdUri);
    httpd_register_uri_handler(httpServer, &statsUri);
    httpd_register_uri_handler(httpServer, &favUri);
    httpd_register_uri_handler(httpServer, &wsUri);
    httpd_register_uri_handler(httpServer, &snapUri);
    httpd_register_uri_handler(httpServer, &vidUri);
  }
}

// 7. HELPER WI-FI MANAGER, INDIKATOR FLASH & mDNS
void setStatusLed(bool on) {
  digitalWrite(STATUS_LED_PIN, on ? LOW : HIGH);
}

void blinkFlashPattern(int times, int onMs, int offMs) {
  for (int i = 0; i < times; i++) {
    digitalWrite(LED_FLASH_PIN, HIGH);
    delay(onMs);
    digitalWrite(LED_FLASH_PIN, LOW);
    if (i + 1 < times) {
      delay(offMs);
    }
  }
  digitalWrite(LED_FLASH_PIN, manualFlashOn ? HIGH : LOW);
}

void blinkFlashConnected(int times) {
  blinkFlashPattern(times, 130, 190);
}

void loadSavedCamWifi() {
  Preferences prefs;
  if (prefs.begin("cam_wifi", true)) {
    savedSsid = prefs.getString("ssid", "");
    savedPass = prefs.getString("pass", "");
    prefs.end();
  }
}

void saveCamWifi(const String &ssid, const String &pass) {
  if (ssid.length() == 0) return;
  savedSsid = ssid;
  savedPass = pass;
  Preferences prefs;
  if (prefs.begin("cam_wifi", false)) {
    prefs.putString("ssid", ssid);
    prefs.putString("pass", pass);
    prefs.end();
  }
}

bool mdnsStarted = false;

void startMDNS() {
  if (mdnsStarted) {
    MDNS.end();
    mdnsStarted = false;
  }
  if (!MDNS.begin(CAM_HOSTNAME)) {
    Serial.println("PERINGATAN: Gagal memulai mDNS!");
    return;
  }
  mdnsStarted = true;
  MDNS.setInstanceName("aksara Robot ESP32-CAM");
  MDNS.addService("http", "tcp", 80);
  Serial.printf("Link mDNS aktif: http://%s.local\n", CAM_HOSTNAME);
}

static esp_timer_handle_t portalBlinkTimer = NULL;
static bool portalLedState = false;
static uint8_t portalFlashTick = 0;

static void portalBlinkCb(void *arg) {
  (void)arg;
  portalLedState = !portalLedState;
  setStatusLed(portalLedState);

  // Kedip singkat lampu Flash 1x setiap ~3 detik (15 * 200ms) saat portal menunggu input
  portalFlashTick = (portalFlashTick + 1) % 15;
  if (portalFlashTick == 0) {
    digitalWrite(LED_FLASH_PIN, HIGH);
  } else if (portalFlashTick == 1) {
    digitalWrite(LED_FLASH_PIN, manualFlashOn ? HIGH : LOW);
  }
}

static void startPortalBlink() {
  portalFlashTick = 0;
  if (portalBlinkTimer == NULL) {
    esp_timer_create_args_t args = {};
    args.callback = &portalBlinkCb;
    args.name = "portal_blink";
    if (esp_timer_create(&args, &portalBlinkTimer) == ESP_OK) {
      esp_timer_start_periodic(portalBlinkTimer, 200000);  // Kedip 200 ms saat portal menunggu input
    }
  }
}

static void stopPortalBlink() {
  if (portalBlinkTimer != NULL) {
    esp_timer_stop(portalBlinkTimer);
    esp_timer_delete(portalBlinkTimer);
    portalBlinkTimer = NULL;
  }
  portalFlashTick = 0;
  digitalWrite(LED_FLASH_PIN, manualFlashOn ? HIGH : LOW);
}

void onCamWiFiEvent(WiFiEvent_t event, WiFiEventInfo_t info) {
  switch (event) {
    case ARDUINO_EVENT_WIFI_STA_GOT_IP:
      wifiDisconnectReason = 0;
      break;
    case ARDUINO_EVENT_WIFI_STA_DISCONNECTED:
      wifiDisconnectReason = info.wifi_sta_disconnected.reason;
      break;
    default:
      break;
  }
}

void onCamPortalAP(WiFiManager *myWiFiManager) {
  startPortalBlink();  // LED status merah kedip cepat + Flash pulse tiap 3s menandakan AP Portal menunggu
  Serial.printf("\n[WIFI-MGR] Portal aktif! Hubungkan HP ke WiFi: %s\n",
                myWiFiManager->getConfigPortalSSID().c_str());
  Serial.printf("[WIFI-MGR] Buka browser ke: http://%s\n", WiFi.softAPIP().toString().c_str());
}

void connectWiFiInitial() {
  pinMode(LED_FLASH_PIN, OUTPUT);
  pinMode(STATUS_LED_PIN, OUTPUT);
  digitalWrite(LED_FLASH_PIN, LOW);

  loadSavedCamWifi();

  WiFi.onEvent(onCamWiFiEvent);
  WiFi.mode(WIFI_STA);
  WiFi.persistent(true);
  WiFi.setHostname(CAM_HOSTNAME);
  WiFi.setSleep(false);
  WiFi.setAutoReconnect(false);                      // Kelola reconnect dari 1 sumber saja di loop() agar tidak tabrakan
  esp_wifi_set_bandwidth(WIFI_IF_STA, WIFI_BW_HT20);  // 20 MHz lebih stabil dari interferensi 2.4 GHz

  /*
  // Aktifkan blok ini jika memakai Static IP:
  if (!WiFi.config(local_IP, gateway, subnet)) {
    Serial.println("Gagal mengatur Static IP");
  }
  */

  esp_reset_reason_t reason = esp_reset_reason();
  if (reason == ESP_RST_BROWNOUT) {
    Serial.println("[PERINGATAN] Reset akibat Brownout terdeteksi! Periksa kestabilan suplai 5V ESP32-CAM.");
  }
  bool isAbnormalReset = (reason == ESP_RST_BROWNOUT || reason == ESP_RST_PANIC || reason == ESP_RST_INT_WDT || reason == ESP_RST_TASK_WDT || reason == ESP_RST_WDT);

  // Jika reboot mendadak (brownout/WDT) saat robot jalan dan SSID tersimpan ada, paksa reconnect langsung
  if (isAbnormalReset && savedSsid.length() > 0) {
    Serial.printf("[WIFI-RECOVERY] Reset tidak normal (%d), mencoba langsung ke '%s'...\n",
                  (int)reason, savedSsid.c_str());
    WiFi.begin(savedSsid.c_str(), savedPass.c_str());
    unsigned long recStart = millis();
    unsigned long lastRecFlash = 0;
    while (WiFi.status() != WL_CONNECTED && millis() - recStart < 15000) {
      setStatusLed((millis() / 200) % 2 == 0);
      if (millis() - lastRecFlash >= 3500) {
        lastRecFlash = millis();
        blinkFlashPattern(2, 45, 75);
      }
      delay(100);
    }
  }

  while (WiFi.status() != WL_CONNECTED) {
    {
      WiFiManager wm;
      wm.setDebugOutput(true);
      wm.resetSettings();  // Setiap boot/reset normal wajib input SSID & password WiFi baru via portal
      wm.setConnectTimeout(15);
      wm.setConfigPortalTimeout(0);  // Tunggu sampai user selesai input WiFi
      wm.setAPCallback(onCamPortalAP);

      Serial.printf("[WIFI-MGR] Membuka hotspot '%s' untuk konfigurasi WiFi...\n", CAM_AP_NAME);
      bool ok = wm.startConfigPortal(CAM_AP_NAME);
      stopPortalBlink();
      if (!ok) {
        Serial.println("[WIFI-MGR] Gagal terhubung, membuka ulang portal...");
        delay(500);
      }
    }
    // Matikan AP portal dengan bersih tanpa me-reset koneksi STA yang sudah terhubung
    WiFi.softAPdisconnect(true);
    WiFi.enableAP(false);
    WiFi.setAutoReconnect(false);
    esp_wifi_set_bandwidth(WIFI_IF_STA, WIFI_BW_HT20);
    delay(300);
  }

  // Simpan SSID/password ke Preferences agar kuat saat reconnect paksa atau recovery
  saveCamWifi(WiFi.SSID(), WiFi.psk());

  // Nonaktifkan Wi-Fi power saving dan pakai daya TX penuh agar jangkauan & throughput maksimal
  esp_wifi_set_ps(WIFI_PS_NONE);
  esp_wifi_set_bandwidth(WIFI_IF_STA, WIFI_BW_HT20);
  WiFi.setTxPower(WIFI_POWER_19_5dBm);
  lastConnectedIp = WiFi.localIP();
  wifiWasConnected = true;
  setStatusLed(true);  // LED status merah menyala solid saat terhubung ke router

  // Kedipkan lampu Flash 4 kali sebagai tanda berhasil terhubung ke router
  Serial.println("[WIFI] Terhubung ke router! Mengedipkan lampu flash 4x...");
  blinkFlashPattern(4, 110, 150);
}

// 8. SETUP & LOOP
void setup() {
  Serial.begin(115200);
  Serial.println("\nMemulai aksara Robot ESP32-CAM...");

  pinMode(LED_FLASH_PIN, OUTPUT);
  digitalWrite(LED_FLASH_PIN, LOW);
  pinMode(STATUS_LED_PIN, OUTPUT);
  setStatusLed(false);

  // Tunggu tegangan stepdown 5V -> 3.3V stabil sebelum init kamera
  delay(250);

  camera_config_t cfg;
  cfg.ledc_channel = LEDC_CHANNEL_0;
  cfg.ledc_timer = LEDC_TIMER_0;
  cfg.pin_d0 = CAM_PIN_D0;
  cfg.pin_d1 = CAM_PIN_D1;
  cfg.pin_d2 = CAM_PIN_D2;
  cfg.pin_d3 = CAM_PIN_D3;
  cfg.pin_d4 = CAM_PIN_D4;
  cfg.pin_d5 = CAM_PIN_D5;
  cfg.pin_d6 = CAM_PIN_D6;
  cfg.pin_d7 = CAM_PIN_D7;
  cfg.pin_xclk = CAM_PIN_XCLK;
  cfg.pin_pclk = CAM_PIN_PCLK;
  cfg.pin_vsync = CAM_PIN_VSYNC;
  cfg.pin_href = CAM_PIN_HREF;
  cfg.pin_sccb_sda = CAM_PIN_SIOD;
  cfg.pin_sccb_scl = CAM_PIN_SIOC;
  cfg.pin_pwdn = CAM_PIN_PWDN;
  cfg.pin_reset = CAM_PIN_RESET;
  cfg.xclk_freq_hz = 20000000;  // 20 MHz penuh agar FPS tinggi & latency kamera rendah
  cfg.pixel_format = PIXFORMAT_JPEG;
  cfg.frame_size = FRAMESIZE_SVGA;  // Alokasi buffer PSRAM cukup hingga SVGA

  if (psramFound()) {
    psramActive = true;
    cfg.jpeg_quality = 10;
    cfg.fb_count = 3;  // Triple buffer PSRAM + GRAB_LATEST agar streaming lancar tanpa antre tunggu
    cfg.grab_mode = CAMERA_GRAB_LATEST;
    cfg.fb_location = CAMERA_FB_IN_PSRAM;
    Serial.println("PSRAM terdeteksi: Triple buffer + GRAB_LATEST aktif.");
  } else {
    psramActive = false;
    cfg.frame_size = FRAMESIZE_SVGA;
    cfg.jpeg_quality = 12;
    cfg.fb_count = 1;
    cfg.grab_mode = CAMERA_GRAB_WHEN_EMPTY;
    cfg.fb_location = CAMERA_FB_IN_DRAM;
    Serial.println("PERINGATAN: PSRAM tidak aktif! Cek menu Tools > PSRAM di Arduino IDE.");
  }

  esp_err_t err = ESP_FAIL;
  for (int attempt = 1; attempt <= 3; attempt++) {
    err = esp_camera_init(&cfg);
    if (err == ESP_OK) break;
    Serial.printf("Init kamera gagal percobaan %d (0x%x), mencoba ulang...\n", attempt, err);
    esp_camera_deinit();
    delay(400);
  }
  if (err != ESP_OK) {
    Serial.printf("Gagal inisialisasi kamera! Kode error: 0x%x. Restart...\n", err);
    for (int i = 0; i < 6; i++) {
      setStatusLed(i % 2 == 0);
      delay(150);
    }
    ESP.restart();
  }

  // Mulai di QVGA (320x240), kualitas 12, GainCeiling 8X & AE 0 agar noise terkendali & gambar tetap terang
  sensor_t *s = esp_camera_sensor_get();
  if (s != NULL) {
    s->set_framesize(s, FRAMESIZE_QVGA);
    s->set_quality(s, 12);
    s->set_gain_ctrl(s, 1);
    s->set_gainceiling(s, (gainceiling_t)GAINCEILING_8X);
    s->set_exposure_ctrl(s, 1);
    s->set_aec2(s, 0);
    s->set_ae_level(s, 0);
    s->set_contrast(s, 0);
  }

  connectWiFiInitial();
  startServers();
  startMDNS();

  Serial.println("\n=== KAMERA aksara SIAP ===");
  Serial.printf("Buka link di browser: http://%s.local\n", CAM_HOSTNAME);
  Serial.print("IP saat ini (cadangan): http://");
  Serial.println(WiFi.localIP());
}

void loop() {
  static bool disconnectAlertSent = false;
  static unsigned long lastQuickRetryMs = 0;
  if (WiFi.status() != WL_CONNECTED) {
    if (wifiWasConnected) {
      wifiWasConnected = false;
      disconnectAlertSent = false;
      wifiLostSinceMs = millis();
      lastQuickRetryMs = 0;
      lastReconnectAttemptMs = millis();
      lastDisconnectFlashMs = millis();
      Serial.printf("Wi-Fi terputus (kode=%u)! Memulai reconnect tunggal...\n", wifiDisconnectReason);
    }

    // Kedipkan LED status merah tiap 200ms selama koneksi terputus
    setStatusLed((millis() / 200) % 2 == 0);

    // 1x percobaan cepat 500ms setelah putus, lalu tiap 5 detik (tanpa tabrakan AutoReconnect)
    if (lastQuickRetryMs == 0 && millis() - wifiLostSinceMs >= 500) {
      lastQuickRetryMs = millis();
      lastReconnectAttemptMs = millis();
      if (savedSsid.length() > 0) {
        WiFi.begin(savedSsid.c_str(), savedPass.c_str());
      } else {
        WiFi.reconnect();
      }
    } else if (millis() - lastReconnectAttemptMs >= 5000) {
      lastReconnectAttemptMs = millis();
      Serial.println("[WIFI] Menyambung ulang dengan kredensial tersimpan...");
      if (savedSsid.length() > 0) {
        WiFi.begin(savedSsid.c_str(), savedPass.c_str());
      } else {
        WiFi.reconnect();
      }
    }

    // Debounce 1.5 detik agar glitch singkat tidak memicu kedip Flash LED
    if (!disconnectAlertSent && millis() - wifiLostSinceMs >= 1500) {
      disconnectAlertSent = true;
      lastDisconnectFlashMs = millis();
      blinkFlashPattern(2, 25, 45);
    } else if (disconnectAlertSent && millis() - lastDisconnectFlashMs >= 6000) {
      lastDisconnectFlashMs = millis();
      blinkFlashPattern(2, 25, 45);
    }
    delay(100);
  } else {
    IPAddress currentIp = WiFi.localIP();
    if (!wifiWasConnected || currentIp != lastConnectedIp) {
      bool ipChanged = (currentIp != lastConnectedIp);
      bool wasDisconnectedLong = (!wifiWasConnected && disconnectAlertSent);
      disconnectAlertSent = false;
      wifiWasConnected = true;
      lastConnectedIp = currentIp;
      saveCamWifi(WiFi.SSID(), WiFi.psk());
      esp_wifi_set_ps(WIFI_PS_NONE);
      esp_wifi_set_bandwidth(WIFI_IF_STA, WIFI_BW_HT20);
      WiFi.setTxPower(WIFI_POWER_19_5dBm);
      if (!mdnsStarted || ipChanged) {
        startMDNS();
      }
      setStatusLed(true);
      if (wasDisconnectedLong) {
        blinkFlashPattern(4, 35, 65);
      }
      Serial.printf("Wi-Fi tersambung kembali! Link: http://%s.local | IP: %s\n",
                    CAM_HOSTNAME, currentIp.toString().c_str());
    }
    delay(150);
  }
}