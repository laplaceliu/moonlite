// MoonLite Host Protocol v1 reference storefront bridge.
// Embed a MoonLite game runtime in an iframe and include this script on the host page.
(function () {
  'use strict';
  const store = {
    saves: new Map(),
    purchases: new Map(),
    leaderboards: new Map(),
    channel: null,
  };

  function loadState() {
    try {
      const raw = localStorage.getItem('moonlite_host_v1');
      if (!raw) return;
      const data = JSON.parse(raw);
      if (data.saves) for (const [k, v] of Object.entries(data.saves)) store.saves.set(k, v);
      if (data.purchases) for (const [k, v] of Object.entries(data.purchases)) store.purchases.set(k, v);
      if (data.leaderboards) for (const [k, v] of Object.entries(data.leaderboards)) store.leaderboards.set(k, v);
    } catch (e) {}
  }

  function persist() {
    try {
      localStorage.setItem('moonlite_host_v1', JSON.stringify({
        saves: Object.fromEntries(store.saves),
        purchases: Object.fromEntries(store.purchases),
        leaderboards: Object.fromEntries(store.leaderboards),
      }));
    } catch (e) {}
  }

  function sendResponse(source, id, ok, result, error) {
    const msg = {
      protocol: 'moonlite.host',
      version: 1,
      id: id,
      type: 'response',
      ok: !!ok,
    };
    if (result !== undefined) msg.result = result;
    if (error) msg.error = String(error);
    source.postMessage(msg, '*');
  }

  function handleRequest(source, msg) {
    const id = msg.id || 0;
    const params = msg.params || {};
    switch (msg.method) {
      case 'host.cloudSave.write':
        if (typeof params.key !== 'string' || typeof params.data !== 'string') {
          return sendResponse(source, id, false, undefined, 'invalid cloudSave.write params');
        }
        store.saves.set(params.key, params.data);
        persist();
        return sendResponse(source, id, true, { saved: true });
      case 'host.cloudSave.read': {
        if (!store.saves.has(params.key)) {
          return sendResponse(source, id, false, undefined, 'cloud save key not found');
        }
        return sendResponse(source, id, true, { data: store.saves.get(params.key) });
      }
      case 'host.leaderboard.submit': {
        const board = String(params.board || 'default');
        const list = store.leaderboards.get(board) || [];
        list.push({ score: Number(params.score) || 0, at: Date.now() });
        list.sort((a, b) => b.score - a.score);
        store.leaderboards.set(board, list.slice(0, 100));
        persist();
        return sendResponse(source, id, true, { rank: list.findIndex((e) => e.score === (Number(params.score) || 0)) + 1 });
      }
      case 'host.iap.purchase': {
        const sku = String(params.product || '');
        if (!sku) return sendResponse(source, id, false, undefined, 'missing product sku');
        // Reference store auto-approves purchases; a real storefront would redirect to checkout.
        store.purchases.set(sku, true);
        persist();
        return sendResponse(source, id, true, { purchased: true });
      }
      case 'host.multiplayer.send': {
        if (store.channel) {
          store.channel.postMessage({ channel: params.channel, data: params.data });
        }
        return sendResponse(source, id, true, { sent: true });
      }
      default:
        return sendResponse(source, id, false, undefined, 'unsupported method: ' + msg.method);
    }
  }

  window.MoonLiteHost = {
    attach(iframe) {
      if (typeof BroadcastChannel !== 'undefined') {
        store.channel = new BroadcastChannel('moonlite.host.multiplayer');
        store.channel.onmessage = (e) => {
          if (iframe && iframe.contentWindow) {
            iframe.contentWindow.postMessage({
              protocol: 'moonlite.host',
              version: 1,
              type: 'event',
              event: 'host.multiplayer.message',
              params: e.data,
            }, '*');
          }
        };
      }
      window.addEventListener('message', (e) => {
        if (!iframe || e.source !== iframe.contentWindow) return;
        const msg = e.data;
        if (!msg || msg.protocol !== 'moonlite.host' || msg.version !== 1) return;
        if (msg.type === 'event' && msg.method === 'host.hello') {
          iframe.contentWindow.postMessage({
            protocol: 'moonlite.host', version: 1, type: 'event', event: 'host.ready', params: {},
          }, '*');
          return;
        }
        if (msg.type === 'request') handleRequest(iframe.contentWindow, msg);
      });
    },
  };

  loadState();
})();
