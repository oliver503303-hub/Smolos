// A module script: imports another module, fetches JSON, uses storage.
import { add, NAME } from './util.mjs';

const results = {};
function done(key, ok, text) {
  results[key] = ok;
  document.getElementById(key).textContent = text;
  if (['module', 'json', 'storage'].every(k => k in results)) {
    const all = Object.values(results).every(Boolean) && window.appRan === true && window.bigOk === true;
    document.body.dataset.ok = all ? 'yes' : 'no';
  }
}

done('module', add(2, 3) === 5 && NAME === 'util', 'module script: ran, add(2, 3) = ' + add(2, 3));
try {
  localStorage.setItem('smolos-test', 'kept');
  const v = localStorage.getItem('smolos-test');
  done('storage', v === 'kept', 'storage: ' + v);
} catch (e) {
  done('storage', false, 'storage: ' + e);
}
fetch('data/info.json', { cache: 'no-store' })
  .then(r => r.ok ? r.json() : Promise.reject(new Error('HTTP ' + r.status)))
  .then(j => done('json', j.name === 'smolos' && j.n === 42, 'fetch: ' + JSON.stringify(j)))
  .catch(e => done('json', false, 'fetch: ' + e));
