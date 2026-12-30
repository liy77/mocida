import assert from 'node:assert/strict';
import test from 'node:test';
import {bridgeRedirect, bridgeUrl, createBridge} from '../../mocida-rs/mui-dev/web/bridge.js';

test('bridge paths stay on the same origin', () => {
  assert.equal(bridgeUrl('/ui/sync', 'https://a.test'), 'https://a.test/ui/sync');
  for (const bad of ['//b.test/x', 'https://b.test/x', 'ui', '/a?b=1']) {
    assert.throws(() => bridgeUrl(bad, 'https://a.test'), bad);
  }
});

test('redirects accept only HTTPS addresses without credentials', () => {
  assert.equal(bridgeRedirect('{"redirect":"https://pay.test/x"}'), 'https://pay.test/x');
  for (const redirect of ['http://pay.test', 'javascript:alert(1)', 'https://u:p@pay.test', 4]) {
    assert.equal(bridgeRedirect(JSON.stringify({redirect})), '');
  }
  assert.equal(bridgeRedirect('nope'), '');
});

test('plain HTTP redirects stay on the same origin', () => {
  const here = 'http://192.168.0.2:8000';
  assert.equal(bridgeRedirect(JSON.stringify({redirect: here + '/pay'}), here), here + '/pay');
  assert.equal(bridgeRedirect('{"redirect":"http://192.168.0.3:8000/pay"}', here), '');
});

async function exchange(cmd, response) {
  const seen = {replies: [], went: []};
  const bridge = createBridge({path: '/ui', cmd: 'api_cmd'}, {
    origin: 'https://a.test',
    take: () => ({request: {cmd, state: {email: 'x'}}, signals: {}}),
    reply: (body, error) => { seen.replies.push({body, error}); return {signals: {api_cmd: 0}}; },
    render: () => {},
    fetcher: async (url, init) => { seen.url = url; seen.init = init; return response(); },
    go: (to) => seen.went.push(to),
  });
  await bridge.start();
  return seen;
}

test('requests are same-origin posts and replies are forwarded', async () => {
  const seen = await exchange(1, () => new Response('{"state":{}}'));
  assert.equal(seen.url, 'https://a.test/ui');
  assert.equal(seen.init.headers['x-mui-bridge'], '1');
  assert.equal(seen.init.redirect, 'error');
  assert.deepEqual(JSON.parse(seen.init.body), {cmd: 1, state: {email: 'x'}});
  assert.deepEqual(seen.replies, [{body: '{"state":{}}', error: ''}]);
});

test('failures become errors and only user commands redirect', async () => {
  assert.equal((await exchange(1, () => new Response('', {status: 500}))).replies[0].error, 'HTTP 500');
  assert.equal((await exchange(1, () => { throw Error('down'); })).replies[0].error, 'network');
  assert.equal((await exchange(1, () => new Response('x'.repeat(300 * 1024)))).replies[0].error, 'network');
  const to = () => new Response('{"state":{},"redirect":"https://pay.test/"}');
  assert.deepEqual((await exchange(0, to)).went, []);
  assert.deepEqual((await exchange(2, to)).went, ['https://pay.test/']);
});
