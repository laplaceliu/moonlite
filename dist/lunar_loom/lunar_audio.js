/* LUNAR LOOM — Generative adaptive soundtrack & procedural SFX (Web Audio API, zero samples). */
(function () {
  'use strict';

  const SCALE = [293.66, 349.23, 392.00, 440.00, 523.25, 587.33, 698.46, 783.99, 880.00, 1046.50];
  const PENTA = [293.66, 349.23, 392.00, 440.00, 523.25, 587.33, 698.46, 783.99, 880.00, 1046.50, 1174.66, 1396.91];

  const CHORDS = [
    { name: 'Dm9',    sub: 73.42,  notes: [146.83, 220.00, 261.63, 329.63, 392.00, 440.00] },
    { name: 'Bbmaj7', sub: 58.27,  notes: [116.54, 174.61, 220.00, 261.63, 329.63, 349.23] },
    { name: 'Gm9',    sub: 98.00,  notes: [98.00, 146.83, 174.61, 220.00, 261.63, 293.66] },
    { name: 'A7sus4', sub: 55.00,  notes: [110.00, 164.81, 196.00, 220.00, 293.66, 329.63] },
  ];

  // 16-step arpeggio contours (indices into PENTA offset per chord); -1 = rest.
  const ARP_PATTERNS = [
    [-1, -1, 2, -1, -1, 4, -1, -1, 1, -1, -1, 5, -1, -1, 3, -1],
    [0, -1, 2, -1, 4, -1, 3, -1, 1, -1, 5, -1, 4, -1, 2, -1],
    [0, 2, 4, -1, 5, 4, 2, -1, 1, 3, 5, 4, 2, -1, 3, 5],
    [0, 2, 4, 5, 7, 5, 4, 2, 1, 3, 5, 7, 6, 4, 3, 2],
  ];

  const A = {
    ctx: null, master: null, musicBus: null, sfxBus: null, reverb: null, delay: null, padFilter: null,
    noiseBuf: null, started: false, muted: false, intensity: 0, bpm: 72, stepDur: 0.208333,
    nextStep: 0, step: 0, timer: null, lastWeave: 0, padGain: null,
  };

  function clamp(v, a, b) { return Math.max(a, Math.min(b, v)); }

  function makeImpulse(ctx, seconds, decay) {
    const len = Math.floor(ctx.sampleRate * seconds);
    const buf = ctx.createBuffer(2, len, ctx.sampleRate);
    for (let ch = 0; ch < 2; ch++) {
      const d = buf.getChannelData(ch);
      for (let i = 0; i < len; i++) {
        const t = i / len;
        d[i] = (Math.random() * 2 - 1) * Math.pow(1 - t, decay) * (i < 400 ? i / 400 : 1);
      }
    }
    return buf;
  }

  function makeNoise(ctx) {
    const len = ctx.sampleRate * 1.2;
    const buf = ctx.createBuffer(1, len, ctx.sampleRate);
    const d = buf.getChannelData(0);
    for (let i = 0; i < len; i++) d[i] = Math.random() * 2 - 1;
    return buf;
  }

  function init() {
    const AC = window.AudioContext || window.webkitAudioContext;
    if (!AC) return false;
    const ctx = new AC();
    A.ctx = ctx;
    A.master = ctx.createGain();
    A.master.gain.value = A.muted ? 0 : 0.60;
    A.master.connect(ctx.destination);

    A.reverb = ctx.createConvolver();
    A.reverb.buffer = makeImpulse(ctx, 3.4, 2.4);
    const revOut = ctx.createGain();
    revOut.gain.value = 0.52;
    A.reverb.connect(revOut);
    revOut.connect(A.master);

    A.delay = ctx.createDelay(1.5);
    A.delay.delayTime.value = 0.4167;
    const fb = ctx.createGain();
    fb.gain.value = 0.36;
    const dFilter = ctx.createBiquadFilter();
    dFilter.type = 'lowpass';
    dFilter.frequency.value = 2400;
    A.delay.connect(dFilter);
    dFilter.connect(fb);
    fb.connect(A.delay);
    const dOut = ctx.createGain();
    dOut.gain.value = 0.42;
    dFilter.connect(dOut);
    dOut.connect(A.master);
    const dToRev = ctx.createGain();
    dToRev.gain.value = 0.35;
    dOut.connect(dToRev);
    dToRev.connect(A.reverb);

    A.musicBus = ctx.createGain();
    A.musicBus.gain.value = 0.82;
    A.musicBus.connect(A.master);
    const musicRev = ctx.createGain();
    musicRev.gain.value = 0.42;
    A.musicBus.connect(musicRev);
    musicRev.connect(A.reverb);

    A.sfxBus = ctx.createGain();
    A.sfxBus.gain.value = 0.92;
    A.sfxBus.connect(A.master);
    const sfxRev = ctx.createGain();
    sfxRev.gain.value = 0.28;
    A.sfxBus.connect(sfxRev);
    sfxRev.connect(A.reverb);

    A.padFilter = ctx.createBiquadFilter();
    A.padFilter.type = 'lowpass';
    A.padFilter.frequency.value = 1050;
    A.padFilter.Q.value = 0.6;
    A.padFilter.connect(A.musicBus);

    const lfo = ctx.createOscillator();
    lfo.frequency.value = 0.055;
    const lfoGain = ctx.createGain();
    lfoGain.gain.value = 280;
    lfo.connect(lfoGain);
    lfoGain.connect(A.padFilter.frequency);
    lfo.start();

    A.noiseBuf = makeNoise(ctx);
    return true;
  }

  function connectOut(node, music, delaySend, revSend) {
    node.connect(music ? A.musicBus : A.sfxBus);
    if (delaySend > 0.001) {
      const s = A.ctx.createGain();
      s.gain.value = delaySend;
      node.connect(s);
      s.connect(A.delay);
    }
    if (revSend > 0.001) {
      const s = A.ctx.createGain();
      s.gain.value = revSend;
      node.connect(s);
      s.connect(A.reverb);
    }
  }

  // ---------- Instruments ----------

  function pluck(t, freq, dur, gain, type, pan, delaySend, revSend, music) {
    const ctx = A.ctx;
    const osc = ctx.createOscillator();
    osc.type = type || 'triangle';
    osc.frequency.setValueAtTime(freq, t);
    const g = ctx.createGain();
    g.gain.setValueAtTime(0.0001, t);
    g.gain.exponentialRampToValueAtTime(Math.max(0.0002, gain), t + 0.008);
    g.gain.exponentialRampToValueAtTime(0.0001, t + dur);
    let out = g;
    if (ctx.createStereoPanner) {
      const p = ctx.createStereoPanner();
      p.pan.setValueAtTime(clamp(pan || 0, -1, 1), t);
      g.connect(p);
      out = p;
    }
    osc.connect(g);
    connectOut(out, !!music, delaySend || 0, revSend || 0.2);
    osc.start(t);
    osc.stop(t + dur + 0.05);
    // Warm octave halo for bell-like shimmer.
    const osc2 = ctx.createOscillator();
    osc2.type = 'sine';
    osc2.frequency.setValueAtTime(freq * 2.0, t);
    const g2 = ctx.createGain();
    g2.gain.setValueAtTime(0.0001, t);
    g2.gain.exponentialRampToValueAtTime(Math.max(0.0002, gain * 0.28), t + 0.012);
    g2.gain.exponentialRampToValueAtTime(0.0001, t + dur * 0.55);
    osc2.connect(g2);
    connectOut(g2, !!music, (delaySend || 0) * 0.6, revSend || 0.2);
    osc2.start(t);
    osc2.stop(t + dur * 0.55 + 0.06);
  }

  function subTone(t, f0, f1, dur, gain) {
    const ctx = A.ctx;
    const osc = ctx.createOscillator();
    osc.type = 'sine';
    osc.frequency.setValueAtTime(f0, t);
    osc.frequency.exponentialRampToValueAtTime(Math.max(20, f1), t + dur);
    const g = ctx.createGain();
    g.gain.setValueAtTime(0.0001, t);
    g.gain.exponentialRampToValueAtTime(Math.max(0.0003, gain), t + 0.018);
    g.gain.exponentialRampToValueAtTime(0.0001, t + dur);
    osc.connect(g);
    connectOut(g, false, 0, 0.06);
    osc.start(t);
    osc.stop(t + dur + 0.05);
  }

  function noiseSweep(t, dur, gain, type, f0, f1, q, music) {
    const ctx = A.ctx;
    const src = ctx.createBufferSource();
    src.buffer = A.noiseBuf;
    src.loop = true;
    const f = ctx.createBiquadFilter();
    f.type = type || 'bandpass';
    f.Q.value = q || 0.8;
    f.frequency.setValueAtTime(f0, t);
    f.frequency.exponentialRampToValueAtTime(Math.max(40, f1), t + dur);
    const g = ctx.createGain();
    g.gain.setValueAtTime(0.0001, t);
    g.gain.exponentialRampToValueAtTime(Math.max(0.0003, gain), t + 0.03);
    g.gain.exponentialRampToValueAtTime(0.0001, t + dur);
    src.connect(f);
    f.connect(g);
    connectOut(g, !!music, 0, 0.25);
    src.start(t, Math.random() * 0.5);
    src.stop(t + dur + 0.05);
  }

  function schedulePad(chord, t, dur) {
    const ctx = A.ctx;
    const gain = ctx.createGain();
    gain.gain.setValueAtTime(0.0001, t);
    gain.gain.linearRampToValueAtTime(1.0, t + 1.7);
    gain.gain.setValueAtTime(1.0, t + Math.max(1.8, dur - 0.5));
    gain.gain.linearRampToValueAtTime(0.0001, t + dur + 2.1);
    gain.connect(A.padFilter);
    const perVoice = 0.042;
    chord.notes.forEach((freq, i) => {
      for (let d = -1; d <= 1; d += 2) {
        const osc = ctx.createOscillator();
        osc.type = i < 2 ? 'triangle' : 'sawtooth';
        osc.frequency.value = freq * (1 + d * 0.0032);
        const vg = ctx.createGain();
        vg.gain.value = perVoice * (i < 2 ? 0.95 : 0.52);
        osc.connect(vg);
        vg.connect(gain);
        osc.start(t);
        osc.stop(t + dur + 2.3);
      }
    });
    // Soft sub bass foundation.
    const sub = ctx.createOscillator();
    sub.type = 'sine';
    sub.frequency.value = chord.sub;
    const sg = ctx.createGain();
    sg.gain.setValueAtTime(0.0001, t);
    sg.gain.linearRampToValueAtTime(0.12, t + 1.2);
    sg.gain.linearRampToValueAtTime(0.0001, t + Math.min(dur, 5.0));
    sub.connect(sg);
    sg.connect(A.musicBus);
    sub.start(t);
    sub.stop(t + Math.min(dur, 5.0) + 0.1);
  }

  function scheduleStep(step, t) {
    const ctx = A.ctx;
    const chordIdx = Math.floor(step / 32) % CHORDS.length;
    const local = step % 32;
    const chord = CHORDS[chordIdx];
    if (local === 0) {
      schedulePad(chord, t, 32 * A.stepDur);
    }
    const level = clamp(A.intensity | 0, 0, 4);
    const patt = ARP_PATTERNS[clamp(level, 0, 3)];
    const contour = patt[local % 16];
    if (contour >= 0 && ctx.currentTime < t + 0.5) {
      // Shift arp notes gently per chord for harmonic motion.
      const shift = chordIdx === 0 ? 0 : (chordIdx === 1 ? -1 : (chordIdx === 2 ? 0 : 1));
      const noteIdx = clamp(contour + (shift < 0 ? 0 : shift) + (local >= 16 ? 1 : 0), 0, PENTA.length - 1);
      let freq = PENTA[noteIdx];
      if (chordIdx === 1) freq *= 0.8909;      // fold into Bb colour
      else if (chordIdx === 3) freq *= 0.9439; // A dominant colour
      const isAccent = (local % 16 === 0 || local % 16 === 8);
      const gain = (level === 0 ? 0.045 : 0.055 + 0.007 * level) * (isAccent ? 1.25 : 0.88);
      pluck(t, freq, 0.8 + (isAccent ? 0.45 : 0), gain, level >= 2 ? 'sawtooth' : 'triangle',
            (local % 2 === 0) ? -0.28 : 0.28, 0.34, 0.32, true);
    }
    // High bells sparkle in intense chapters.
    if (level >= 2 && (local === 6 || local === 22)) {
      const top = chord.notes[4] * 4.0;
      pluck(t, top, 1.4, 0.022 + 0.006 * level, 'sine', (local === 6 ? 0.45 : -0.45), 0.55, 0.5, true);
    }
    // Soft pulse & brushed shaker for chapters II / III.
    if (level >= 2) {
      if (local % 8 === 0) subTone(t, chord.sub * 1.0, chord.sub * 0.72, 0.32, 0.085);
      if (local % 4 === 2) noiseSweep(t, 0.09, 0.018 + 0.004 * level, 'highpass', 5200, 7600, 1.0, true);
    }
    if (level >= 3 && local % 16 === 12) {
      noiseSweep(t, 0.22, 0.035, 'bandpass', 1400, 4200, 1.2, true);
    }
  }

  function scheduler() {
    if (!A.ctx || !A.started) return;
    const now = A.ctx.currentTime;
    while (A.nextStep < now + 0.24) {
      scheduleStep(A.step, A.nextStep);
      A.nextStep += A.stepDur;
      A.step++;
    }
  }

  function start() {
    try {
      if (!A.ctx) {
        if (!init()) return;
      }
      if (A.ctx.state === 'suspended') A.ctx.resume();
      if (A.started) return;
      A.started = true;
      A.nextStep = A.ctx.currentTime + 0.12;
      A.step = 0;
      A.timer = setInterval(scheduler, 55);
      scheduler();
    } catch (e) { console.warn('[LunarAudio] start failed', e); }
  }

  function setIntensity(level) {
    A.intensity = clamp(Number(level) || 0, 0, 4);
    if (!A.ctx) return;
    const t = A.ctx.currentTime;
    try {
      A.padFilter.frequency.setTargetAtTime(940 + A.intensity * 270, t, 0.8);
      A.musicBus.gain.setTargetAtTime(0.76 + A.intensity * 0.045, t, 0.6);
      A.sfxBus.gain.setTargetAtTime(0.92, t, 0.3);
    } catch (e) {}
  }

  function setMuted(m) {
    A.muted = !!m;
    if (A.ctx && A.master) {
      A.master.gain.setTargetAtTime(A.muted ? 0.0 : 0.60, A.ctx.currentTime, 0.08);
    }
    return A.muted;
  }

  // ---------- SFX ----------

  function sfx(name, value) {
    if (!A.ctx || !A.started) return;
    try {
      const ctx = A.ctx;
      const t = ctx.currentTime + 0.012;
      const v = Number(value) || 0;
      switch (name) {
        case 'weave': {
          if (t - A.lastWeave < 0.04) return;
          A.lastWeave = t;
          const freq = SCALE[clamp(Math.floor(v / 2) % 6, 0, 5)];
          pluck(t, freq * 1.5, 0.16, 0.028, 'triangle', ((v % 4) - 1.5) * 0.2, 0.25, 0.2, false);
          break;
        }
        case 'start':
          pluck(t, 293.66, 1.2, 0.07, 'triangle', -0.2, 0.4, 0.5, false);
          pluck(t + 0.09, 440.0, 1.3, 0.065, 'triangle', 0.2, 0.4, 0.5, false);
          pluck(t + 0.19, 587.33, 1.6, 0.065, 'sine', 0.0, 0.5, 0.55, false);
          noiseSweep(t, 0.7, 0.05, 'bandpass', 500, 4200, 0.8, false);
          break;
        case 'roundStart': {
          subTone(t, 92, 52, 0.7, 0.2);
          const base = [293.66, 440.0, 587.33, 698.46, 880.0];
          base.forEach((f, i) => pluck(t + i * 0.075, f, 1.6, 0.06, i % 2 ? 'triangle' : 'sine', (i - 2) * 0.22, 0.45, 0.55, false));
          noiseSweep(t, 0.9, 0.055, 'bandpass', 350, 6200, 0.7, false);
          break;
        }
        case 'loop': {
          const c = clamp(Math.round(v), 1, 9);
          const baseIdx = clamp(c - 1, 0, 4);
          subTone(t, 120 - c * 4, 58, 0.28, 0.17);
          const steps = 5 + Math.min(3, c - 1);
          for (let i = 0; i < steps; i++) {
            const idx = clamp(baseIdx + i, 0, PENTA.length - 1);
            const f = PENTA[idx] * (i > 2 ? 2.0 : 1.0);
            pluck(t + i * 0.055, f, 1.15 + i * 0.08, 0.085 + 0.006 * c, i % 2 ? 'sine' : 'triangle',
                  (i % 2 ? 0.34 : -0.34), 0.42, 0.5, false);
          }
          noiseSweep(t, 0.42, 0.085, 'bandpass', 5200, 2600, 0.9, false);
          noiseSweep(t + 0.03, 0.6, 0.045, 'highpass', 7000, 9000, 0.8, false);
          if (c >= 5) pluck(t + 0.34, PENTA[9] * 1.5, 1.6, 0.08, 'sine', 0.0, 0.55, 0.6, false);
          break;
        }
        case 'cut':
          subTone(t, 240, 72, 0.22, 0.13);
          noiseSweep(t, 0.22, 0.12, 'lowpass', 2400, 380, 1.4, false);
          pluck(t + 0.02, 196, 0.22, 0.06, 'sawtooth', 0.15, 0.1, 0.2, false);
          break;
        case 'pulse':
          subTone(t, 150, 42, 0.42, 0.24);
          noiseSweep(t, 0.5, 0.16, 'lowpass', 520, 4800, 1.1, false);
          noiseSweep(t + 0.08, 0.4, 0.06, 'highpass', 6200, 9000, 0.8, false);
          pluck(t + 0.02, 880, 1.1, 0.07, 'sine', -0.2, 0.45, 0.5, false);
          pluck(t + 0.10, 1174.66, 1.0, 0.055, 'sine', 0.2, 0.45, 0.5, false);
          break;
        case 'dash':
          noiseSweep(t, 0.24, 0.11, 'bandpass', 900, 4200, 0.9, false);
          subTone(t, 440, 720, 0.16, 0.045);
          break;
        case 'hit':
          subTone(t, 110, 45, 0.32, 0.24);
          noiseSweep(t, 0.28, 0.18, 'lowpass', 1600, 260, 1.2, false);
          pluck(t, 233.08, 0.35, 0.10, 'sawtooth', -0.1, 0.1, 0.25, false);
          pluck(t + 0.01, 246.94, 0.35, 0.10, 'sawtooth', 0.1, 0.1, 0.25, false);
          break;
        case 'spawn':
          pluck(t, 174, 0.28, 0.045, 'sine', -0.25, 0.25, 0.35, false);
          subTone(t, 140, 240, 0.24, 0.045);
          break;
        case 'relocate':
          noiseSweep(t, 0.34, 0.085, 'bandpass', 3800, 700, 1.2, false);
          pluck(t + 0.05, 440, 0.6, 0.055, 'triangle', 0.2, 0.35, 0.4, false);
          pluck(t + 0.14, 587.33, 0.7, 0.055, 'triangle', -0.2, 0.35, 0.4, false);
          break;
        case 'corrupt':
          subTone(t, 96, 46, 0.55, 0.20);
          noiseSweep(t, 0.6, 0.14, 'lowpass', 860, 240, 1.6, false);
          pluck(t, 110, 0.6, 0.09, 'sawtooth', -0.15, 0.2, 0.35, false);
          pluck(t + 0.06, 155.56, 0.55, 0.075, 'sawtooth', 0.15, 0.2, 0.35, false);
          break;
        case 'bossSpawn':
          subTone(t, 73.42, 36.71, 1.2, 0.26);
          pluck(t, 73.42, 1.3, 0.10, 'sawtooth', -0.2, 0.3, 0.5, false);
          pluck(t, 110.0, 1.3, 0.08, 'sawtooth', 0.2, 0.3, 0.5, false);
          noiseSweep(t, 1.1, 0.12, 'bandpass', 300, 1800, 1.2, false);
          break;
        case 'bossHit':
          subTone(t, 130, 52, 0.28, 0.20);
          pluck(t, 220.0, 0.55, 0.12, 'square', -0.25, 0.25, 0.35, false);
          pluck(t + 0.02, 329.63, 0.5, 0.08, 'triangle', 0.25, 0.25, 0.35, false);
          noiseSweep(t, 0.3, 0.12, 'bandpass', 2600, 900, 1.1, false);
          break;
        case 'bossDown':
          subTone(t, 90, 28, 1.25, 0.30);
          noiseSweep(t, 1.3, 0.20, 'lowpass', 4200, 180, 1.3, false);
          [293.66, 440.0, 587.33, 880.0, 1174.66, 1396.91].forEach((f, i) => {
            pluck(t + 0.16 + i * 0.075, f, 1.9, 0.085, i % 2 ? 'sine' : 'triangle', (i - 2.5) * 0.18, 0.45, 0.6, false);
          });
          break;
        case 'enemyDown':
          subTone(t, 190, 70, 0.16, 0.09);
          noiseSweep(t, 0.16, 0.07, 'bandpass', 2600, 800, 1.4, false);
          pluck(t, 698.46, 0.4, 0.04, 'sine', 0.15, 0.3, 0.35, false);
          break;
        case 'roundClear': {
          subTone(t, 82, 42, 0.9, 0.20);
          const seq = [293.66, 440.0, 587.33, 698.46, 880.0, 1046.5, 1174.66, 1396.91];
          seq.forEach((f, i) => {
            pluck(t + i * 0.075, f, 1.9 - i * 0.06, 0.085, i % 2 ? 'sine' : 'triangle', (i - 3.5) * 0.17, 0.45, 0.55, false);
          });
          [146.83, 220.0, 293.66, 440.0].forEach((f, i) => pluck(t + 0.02 * i, f, 2.7, 0.07, 'sawtooth', (i - 1.5) * 0.2, 0.0, 0.55, false));
          noiseSweep(t, 1.2, 0.075, 'highpass', 4600, 8800, 0.8, false);
          break;
        }
        case 'victory': {
          subTone(t, 73.42, 36.71, 1.6, 0.24);
          const seq = [293.66, 392.0, 523.25, 659.25, 783.99, 1046.5, 1318.51, 1567.98];
          seq.forEach((f, i) => {
            pluck(t + i * 0.11, f, 2.6, 0.10, i % 2 ? 'sine' : 'triangle', (i - 3.5) * 0.15, 0.5, 0.62, false);
          });
          [73.42, 146.83, 220.0, 293.66, 369.99, 440.0].forEach((f, i) => pluck(t + i * 0.03, f, 3.2, 0.08, 'sawtooth', (i - 2.5) * 0.18, 0.0, 0.6, false));
          noiseSweep(t + 0.1, 1.8, 0.08, 'highpass', 5200, 9200, 0.8, false);
          break;
        }
        case 'defeat':
          subTone(t, 92, 30, 1.2, 0.24);
          [293.66, 261.63, 233.08, 220.0, 174.61].forEach((f, i) => {
            pluck(t + i * 0.16, f, 1.6, 0.075, 'triangle', (i - 2) * 0.18, 0.4, 0.55, false);
          });
          noiseSweep(t, 1.0, 0.08, 'lowpass', 1800, 200, 1.3, false);
          break;
        default:
          break;
      }
    } catch (e) { /* audio must never break gameplay */ }
  }

  window.LunarAudio = { start, setIntensity, setMuted, sfx, get muted() { return A.muted; }, get ready() { return A.started; } };
})();
