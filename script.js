/* ════════════════════════════════════════════════════════
   TERRARIA — Agrotech Monitor
   script.js

   ThingSpeak Fields:
     field1 → Kelembaban Tanah (%)
     field2 → Suhu Udara (°C)
     field3 → CMD Relay 1 / Kipas  (0 = OFF, 1 = ON)
     field4 → CMD Relay 2 / Pompa  (0 = OFF, 1 = ON)
   ════════════════════════════════════════════════════════ */

'use strict';

/* ── Konfigurasi ThingSpeak ─────────────────────────── */
let CHANNEL_ID = '3403064';
let READ_KEY   = 'NYVNF2XEU94DDSTE';
let WRITE_KEY  = 'MPTKUKR7MQONKJIG';

const REFRESH_INTERVAL = 30;  // detik
const TS_BASE_URL      = 'https://api.thingspeak.com';
const HISTORY_COUNT    = 20;  // jumlah data point chart

/* ── State Relay ────────────────────────────────────── */
const relayState = { 1: false, 2: false };

/* ── Timer ──────────────────────────────────────────── */
let countdown    = REFRESH_INTERVAL;
let refreshTimer = null;

/* ════════════════════════════════════════════════════════
   GAUGE
   Arc length dari SVG path = 289px (setengah lingkaran)
   ════════════════════════════════════════════════════════ */
const GAUGE_ARC_LEN = 289;

function setGauge(pct) {
  pct = Math.max(0, Math.min(100, pct));

  // Fill arc
  const fill   = document.getElementById('gaugeFill');
  const offset = GAUGE_ARC_LEN * (1 - pct / 100);
  fill.style.strokeDashoffset = offset;

  // Needle: -90° (kiri/0%) → +90° (kanan/100%)
  const needle = document.getElementById('gaugeNeedle');
  const deg    = -90 + (pct / 100) * 180;
  needle.setAttribute('transform', `rotate(${deg} 120 128)`);

  // Nilai numerik
  document.getElementById('soilVal').textContent = Math.round(pct);

  // Badge status
  const badge = document.getElementById('soilStatus');
  if (pct < 35) {
    badge.className   = 'gauge-status dry';
    badge.textContent = 'KERING — Pompa Butuh Aktif';
  } else if (pct > 70) {
    badge.className   = 'gauge-status wet';
    badge.textContent = 'BASAH — Tanah Lembab';
  } else {
    badge.className   = 'gauge-status ok';
    badge.textContent = 'OPTIMAL — Kelembaban Baik';
  }
}

/* ════════════════════════════════════════════════════════
   LINE CHART — Chart.js
   ════════════════════════════════════════════════════════ */
const ctx       = document.getElementById('tempChart').getContext('2d');
const tempChart = new Chart(ctx, {
  type: 'line',
  data: {
    labels: [],
    datasets: [{
      label: 'Suhu (°C)',
      data: [],
      borderColor: '#ECB65F',
      backgroundColor: 'rgba(236,182,95,0.07)',
      borderWidth: 2,
      pointBackgroundColor: '#ECB65F',
      pointBorderColor: '#0D1208',
      pointBorderWidth: 2,
      pointRadius: 4,
      pointHoverRadius: 6,
      tension: 0.4,
      fill: true,
    }],
  },
  options: {
    responsive: true,
    maintainAspectRatio: false,
    animation: { duration: 600 },
    interaction: { mode: 'index', intersect: false },
    plugins: {
      legend: { display: false },
      tooltip: {
        backgroundColor: '#192010',
        borderColor: '#2a3a1a',
        borderWidth: 1,
        titleColor: '#A5CF83',
        bodyColor: '#ECB65F',
        titleFont: { family: 'JetBrains Mono', size: 10 },
        bodyFont:  { family: 'JetBrains Mono', size: 12 },
        callbacks: {
          label: (ctx) => ` ${ctx.parsed.y.toFixed(1)} °C`,
        },
      },
    },
    scales: {
      x: {
        grid:  { color: '#2a3a1a' },
        ticks: {
          color: '#4a5e38',
          font: { family: 'JetBrains Mono', size: 9 },
          maxTicksLimit: 8,
        },
      },
      y: {
        grid:  { color: '#2a3a1a' },
        ticks: {
          color: '#4a5e38',
          font: { family: 'JetBrains Mono', size: 10 },
          callback: (v) => v + '°',
        },
        suggestedMin: 20,
        suggestedMax: 40,
      },
    },
  },
});

function updateChart(labels, values) {
  tempChart.data.labels              = labels;
  tempChart.data.datasets[0].data   = values;
  tempChart.update('active');

  if (!values.length) return;

  const cur = values[values.length - 1];
  const min = Math.min(...values);
  const max = Math.max(...values);
  const avg = values.reduce((a, b) => a + b, 0) / values.length;

  document.getElementById('tCur').textContent = cur.toFixed(1) + '°';
  document.getElementById('tMin').textContent = min.toFixed(1) + '°';
  document.getElementById('tMax').textContent = max.toFixed(1) + '°';
  document.getElementById('tAvg').textContent = avg.toFixed(1) + '°';
}

/* ════════════════════════════════════════════════════════
   RELAY UI
   ════════════════════════════════════════════════════════ */
function updateRelayUI(ch, isOn) {
  relayState[ch] = isOn;

  const badge  = document.getElementById(`relay${ch}Badge`);
  const toggle = document.getElementById(`relay${ch}Toggle`);

  toggle.checked = isOn;

  if (isOn) {
    badge.className   = 'relay-state-badge on';
    badge.textContent = '● AKTIF';
  } else {
    badge.className   = 'relay-state-badge off';
    badge.textContent = '● MATI';
  }

  // Ringkasan bawah
  const name = ch === 1 ? 'Kipas' : 'Pompa';
  const id   = ch === 1 ? 'mFan' : 'mPump';
  document.getElementById(id).textContent = isOn
    ? (ch === 1 ? '🌀 ON' : '💧 ON')
    : '— OFF';
}

/* ════════════════════════════════════════════════════════
   TOGGLE RELAY → ThingSpeak Write
   ════════════════════════════════════════════════════════ */
async function toggleRelay(ch, state) {
  if (!WRITE_KEY) {
    addLog('err', 'Write API Key belum diisi!');
    // Kembalikan toggle ke posisi sebelumnya
    document.getElementById(`relay${ch}Toggle`).checked = relayState[ch];
    return;
  }

  const field = ch === 1 ? 'field3' : 'field4';
  const val   = state ? 1 : 0;
  const url   = `${TS_BASE_URL}/update?api_key=${WRITE_KEY}&${field}=${val}`;

  try {
    const res  = await fetch(url);
    const text = await res.text();

    if (parseInt(text) > 0) {
      updateRelayUI(ch, state);
      const name = ch === 1 ? 'Kipas' : 'Pompa';
      addLog(state ? 'info' : 'warn', `${name} di-${state ? 'ON' : 'OFF'} via dashboard`);
    } else {
      addLog('err', `Gagal kirim perintah relay ${ch} — cek Write Key`);
      document.getElementById(`relay${ch}Toggle`).checked = relayState[ch];
    }
  } catch (err) {
    addLog('err', 'Koneksi ThingSpeak gagal: ' + err.message);
    document.getElementById(`relay${ch}Toggle`).checked = relayState[ch];
  }
}

/* ════════════════════════════════════════════════════════
   FETCH DATA dari ThingSpeak
   ════════════════════════════════════════════════════════ */
async function fetchData() {
  if (!CHANNEL_ID || !READ_KEY) return;

  const url = `${TS_BASE_URL}/channels/${CHANNEL_ID}/feeds.json`
            + `?api_key=${READ_KEY}&results=${HISTORY_COUNT}`;

  try {
    const res  = await fetch(url);
    const json = await res.json();

    if (!json.feeds || !json.feeds.length) {
      setConnectionStatus('error', 'Tidak ada data');
      addLog('err', 'Respons ThingSpeak kosong');
      return;
    }

    setConnectionStatus('live', 'Terhubung');

    const feeds  = json.feeds;
    const latest = feeds[feeds.length - 1];

    /* ── Kelembaban Tanah (field1) ── */
    const soilPct = parseFloat(latest.field1) || 0;
    setGauge(soilPct);
    document.getElementById('mSoil').textContent = soilPct.toFixed(1) + ' %';

    /* ── Suhu — Line Chart (field2) ── */
    const labels = feeds.map((f) => {
      const d = new Date(f.created_at);
      return d.toLocaleTimeString('id-ID', { hour: '2-digit', minute: '2-digit' });
    });
    const temps = feeds
      .map((f) => parseFloat(f.field2))
      .filter((v) => !isNaN(v));
    updateChart(labels.slice(-temps.length), temps);
    const latestTemp = parseFloat(latest.field2) || 0;
    document.getElementById('mTemp').textContent = latestTemp.toFixed(1) + ' °C';

    /* ── Status Relay read-back (field3, field4) ── */
    const r1 = parseInt(latest.field3) === 1;
    const r2 = parseInt(latest.field4) === 1;
    updateRelayUI(1, r1);
    updateRelayUI(2, r2);

    /* ── Timestamp ── */
    const now = new Date();
    document.getElementById('lastUpdate').textContent =
      'Update: ' + now.toLocaleTimeString('id-ID');

    addLog('info',
      `Tanah: ${soilPct.toFixed(1)}% | Suhu: ${latestTemp.toFixed(1)}°C`
      + ` | Kipas: ${r1 ? 'ON' : 'OFF'} | Pompa: ${r2 ? 'ON' : 'OFF'}`
    );

  } catch (err) {
    setConnectionStatus('error', 'Koneksi gagal');
    addLog('err', 'Fetch error: ' + err.message);
  }
}

/* ════════════════════════════════════════════════════════
   STATUS INDICATOR
   ════════════════════════════════════════════════════════ */
function setConnectionStatus(state, text) {
  const dot  = document.getElementById('statusDot');
  const span = document.getElementById('statusText');
  dot.className    = 'dot ' + (state === 'live' ? 'live' : 'error');
  span.textContent = text;
}

/* ════════════════════════════════════════════════════════
   ACTIVITY LOG
   ════════════════════════════════════════════════════════ */
function addLog(type, msg) {
  const wrap = document.getElementById('logWrap');
  const ts   = new Date().toLocaleTimeString('id-ID');

  const div        = document.createElement('div');
  div.className    = `log-entry ${type}`;
  div.innerHTML    = `<span class="ts">${ts}</span><span class="msg">${msg}</span>`;
  wrap.insertBefore(div, wrap.firstChild);

  // Batasi 50 entri
  while (wrap.children.length > 50) {
    wrap.removeChild(wrap.lastChild);
  }
}

/* ════════════════════════════════════════════════════════
   APPLY CONFIG (dipanggil dari tombol di index.html)
   ════════════════════════════════════════════════════════ */
function applyConfig() {
  CHANNEL_ID = document.getElementById('cfgChannel').value.trim();
  READ_KEY   = document.getElementById('cfgReadKey').value.trim();
  WRITE_KEY  = document.getElementById('cfgWriteKey').value.trim();

  if (!CHANNEL_ID || !READ_KEY) {
    addLog('err', 'Channel ID dan Read API Key wajib diisi!');
    return;
  }

  addLog('info', `Konfigurasi OK — Channel: ${CHANNEL_ID}`);
  startRefreshCycle();
}

/* ════════════════════════════════════════════════════════
   REFRESH CYCLE
   ════════════════════════════════════════════════════════ */
function startRefreshCycle() {
  if (refreshTimer) clearInterval(refreshTimer);

  countdown = REFRESH_INTERVAL;
  document.getElementById('refreshCounter').textContent = countdown;

  // Ambil data langsung
  fetchData();

  refreshTimer = setInterval(() => {
    countdown--;
    document.getElementById('refreshCounter').textContent = countdown;

    if (countdown <= 0) {
      countdown = REFRESH_INTERVAL;
      fetchData();
    }
  }, 1000);
}

/* ════════════════════════════════════════════════════════
   INIT
   ════════════════════════════════════════════════════════ */
(function init() {
  setGauge(0); // tampilkan gauge kosong saat load
})();
