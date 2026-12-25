import assert from 'node:assert/strict';
import { test } from 'node:test';
import { getCurrentWebview, getCurrentWindow, invoke, listen, open, openExternal } from './platform.ts';

function fakeBezel(search = '') {
  const calls: Array<[string, unknown]> = [];
  const handlers = new Map<string, Set<(detail: unknown) => void>>();
  const bezel = {
    invoke(cmd: string, payload?: unknown) {
      calls.push([cmd, payload]);
      return cmd === 'fails' ? Promise.reject(new Error('pro-locked: no')) : Promise.resolve('ok');
    },
    on(name: string, handler: (detail: unknown) => void) {
      const set = handlers.get(name) ?? new Set();
      handlers.set(name, set.add(handler));
      return () => { set.delete(handler); };
    },
  };
  Object.assign(globalThis, { window: { bezel, location: { search } } });
  const emit = (name: string, detail: unknown) => handlers.get(name)?.forEach((handler) => handler(detail));
  return { calls, emit };
}

test('Bezel commands keep their arguments and reject with the error string', async () => {
  const { calls } = fakeBezel();
  assert.equal(await invoke('get_recording', { id: '1' }), 'ok');
  assert.deepEqual(calls[0], ['get_recording', { id: '1' }]);
  await assert.rejects(invoke('fails'), (error) => error === 'pro-locked: no');
});

test('events carry their name and payload until unlistened', async () => {
  const { emit } = fakeBezel();
  const seen: unknown[] = [];
  const stop = await listen<number>('recording-added', (event) => seen.push([event.event, event.payload]));
  emit('recording-added', 1);
  stop();
  emit('recording-added', 2);
  assert.deepEqual(seen, [['recording-added', 1]]);
});

test('file drops arrive as enter, leave and drop', async () => {
  const { emit } = fakeBezel();
  const seen: unknown[] = [];
  const stop = await getCurrentWebview().onDragDropEvent((event) => seen.push(event.payload));
  emit('bezel:drag-enter', { paths: ['/a.wav'], x: 1, y: 2 });
  emit('bezel:drag-leave', {});
  emit('bezel:drop', { paths: ['/a.wav'], x: 3, y: 4 });
  stop();
  emit('bezel:drop', { paths: ['/b.wav'] });
  assert.deepEqual(seen, [
    { type: 'enter', paths: ['/a.wav'], position: { x: 1, y: 2 } },
    { type: 'leave' },
    { type: 'drop', paths: ['/a.wav'], position: { x: 3, y: 4 } },
  ]);
});

test('Bezel window, dialog and link calls use the Bezel commands', async () => {
  const { calls } = fakeBezel('?window=meeting-reminder');
  assert.equal(getCurrentWindow().label, 'meeting-reminder');
  await getCurrentWindow().startDragging();
  await open({ multiple: false, filters: [{ name: 'Audio', extensions: ['wav', 'mp3'] }] });
  await open({ directory: true, defaultPath: '/models' });
  await openExternal('https://example.com');
  assert.deepEqual(calls, [
    ['bezel.window.startDragging', {}],
    ['bezel.dialog.openFile', { title: undefined, directory: undefined, multiple: false, defaultPath: undefined, extensions: 'wav,mp3' }],
    ['bezel.dialog.openFile', { title: undefined, directory: true, multiple: undefined, defaultPath: '/models', extensions: undefined }],
    ['bezel.opener.openUrl', { url: 'https://example.com' }],
  ]);
  fakeBezel();
  assert.equal(getCurrentWindow().label, 'main');
});

test('without window.bezel every call says why it fails', async () => {
  Object.assign(globalThis, { window: { location: { search: '' } } });
  await assert.rejects(invoke('get_settings'), (error) => error === 'This page works only inside the UltraVox app.');
  await assert.rejects(listen('navigate-to', () => undefined), /only inside the UltraVox app/);
});
