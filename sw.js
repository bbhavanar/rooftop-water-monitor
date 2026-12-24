/* Water Monitor app: opens even with a bad connection.
   The page itself always comes fresh from the internet when it can (so updates arrive at once);
   the saved copy is only used when there is no connection.
   Tank readings (ThingSpeak) are never saved here: they always come live. */
const CACHE = 'wm-shell-v1';
const SHELL = ['./', 'manifest.webmanifest', 'icons/icon-192.png', 'icons/icon-512.png', 'icons/apple-touch-icon.png'];

self.addEventListener('install', e => {
  e.waitUntil(caches.open(CACHE).then(c => c.addAll(SHELL)).then(() => self.skipWaiting()));
});
self.addEventListener('activate', e => {
  e.waitUntil(caches.keys().then(ks => Promise.all(ks.filter(k => k !== CACHE).map(k => caches.delete(k)))).then(() => self.clients.claim()));
});
self.addEventListener('fetch', e => {
  const u = new URL(e.request.url);
  if (e.request.method !== 'GET' || u.origin !== location.origin || u.pathname.includes('/ota/') || u.pathname.includes('/apk/')) return; /* live data, fonts, 3D library: straight to the internet */
  e.respondWith(
    fetch(e.request, {cache: 'no-store'}).then(r => {
      if (r.ok && (e.request.mode === 'navigate' || SHELL.some(s => u.pathname.endsWith(s.replace('./', ''))))) {
        const copy = r.clone();
        caches.open(CACHE).then(c => c.put(e.request.mode === 'navigate' ? './' : e.request, copy));
      }
      return r;
    }).catch(() => caches.match(e.request.mode === 'navigate' ? './' : e.request, {ignoreSearch: true}))
  );
});
