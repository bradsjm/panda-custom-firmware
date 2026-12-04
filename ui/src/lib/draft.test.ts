// SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
// SPDX-License-Identifier: GPL-3.0-or-later
/* Contract: useDraft keeps the edits of a form by key outside the component, so a call with the same key after a tab switch (a new
 * mount) returns the same edits; a settings reload does not overwrite a dirty draft but marks it moved; edits that return to the
 * saved values, a saved document that already holds the edits, and reset all drop the draft; two sets in one event both apply.
 * Defects that fail these tests: the draft lives in component state and is lost on unmount; a reload replaces the edits; moved
 * stays false after a reload; a draft equal to the saved values still counts as dirty; a second set starts again from the saved
 * values and loses the first edit; two forms share one draft; a draft that the saved values caught up with comes back as a moved
 * change when the saved values change again.
 * Why no stronger test exists: the UI has no component test runner, and useDraft holds no hook state, so a plain call is the same
 * call that a form render makes. */
// @ts-expect-error -- bun:test types are not installed for tsc.
import { expect, test } from 'bun:test';
import { useDraft } from './draft';

test('a draft outlives the form and follows the saved values only while clean', () => {
  /* saved: the saved values of the form. */
  let saved = { host: 'a', port: '1883' };
  expect(useDraft('t1', saved)).toMatchObject({ d: saved, dirty: false, moved: false });
  useDraft('t1', saved).set({ host: 'b' });
  /* A new call with the same key stands for the form after a tab switch. */
  expect(useDraft('t1', saved)).toMatchObject({ d: { host: 'b', port: '1883' }, dirty: true, moved: false });
  /* Another key holds its own draft. */
  expect(useDraft('t2', saved)).toMatchObject({ d: saved, dirty: false });
  /* A reload of other saved values keeps the edits and marks them moved. */
  saved = { host: 'a', port: '1884' };
  expect(useDraft('t1', saved)).toMatchObject({ d: { host: 'b', port: '1883' }, dirty: true, moved: true });
  /* Reset drops the edits, so the form shows the new saved values. */
  useDraft('t1', saved).reset();
  expect(useDraft('t1', saved)).toMatchObject({ d: saved, dirty: false, moved: false });
});

test('edits that match the saved values drop the draft, and two sets in one event both apply', () => {
  /* saved: the saved values of the form; f: the draft of one render, whose set calls run in one event. */
  let saved = { a: 1, b: 2 };
  const f = useDraft('t3', saved);
  f.set({ a: 5 });
  f.set({ b: 6 });
  expect(useDraft('t3', saved)).toMatchObject({ d: { a: 5, b: 6 }, dirty: true });
  /* Edits back to the start values drop the draft. */
  useDraft('t3', saved).set({ a: 1, b: 2 });
  expect(useDraft('t3', saved)).toMatchObject({ d: saved, dirty: false });
  /* A save elsewhere of the same values as the edits leaves nothing to save, and the next edit starts from the new saved values. */
  useDraft('t3', saved).set({ a: 7 });
  saved = { a: 7, b: 2 };
  expect(useDraft('t3', saved)).toMatchObject({ dirty: false, moved: false });
  useDraft('t3', saved).set({ b: 8 });
  expect(useDraft('t3', saved)).toMatchObject({ d: { a: 7, b: 8 }, dirty: true, moved: false });
});

test('a draft that the saved values caught up with stays dropped when they change again', () => {
  /* saved: the saved values of the form. */
  let saved = { c: 40 };
  useDraft('t4', saved).set({ c: 45 });
  /* A change elsewhere saves the same value as the edit, and the form shows no change. */
  saved = { c: 45 };
  expect(useDraft('t4', saved)).toMatchObject({ d: { c: 45 }, dirty: false, moved: false });
  /* A later change elsewhere shows the new saved value, not the old edit as a moved change. */
  saved = { c: 50 };
  expect(useDraft('t4', saved)).toMatchObject({ d: { c: 50 }, dirty: false, moved: false });
});
