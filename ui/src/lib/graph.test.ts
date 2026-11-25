// SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
// SPDX-License-Identifier: GPL-3.0-or-later
// @ts-nocheck -- Bun test file; bun:test types are not installed for tsc.
/* Tests of segPaths in graph.ts, the segment builder that the power graph and the heater graph share, and of powerAxis, the
 * y-axis rule of the power graph. powerAxis contract: the top is the rounded data top; a limit up to 1.5 times it stretches the
 * axis to include the limit and draws its line; a farther limit draws no line and keeps the data top.
 * Contract: point i draws at x = x0 + i; a null point ends a segment, so it draws a gap; a lone point draws a zero-length dot; an
 * all-null series draws nothing; y maps bottom to 100 and top to 0, and a value below bottom draws at bottom.
 * Defect: a gap that a line bridges, so a missed second looks like a valid reading; a lone point that draws nothing; a series that
 * aligns left instead of right; or a y scale that ignores the bottom, so the heater graph with a 20 °C floor draws off the plot;
 * a far limit that flattens the power plot, or a near limit that draws off the plot.
 * Why no stronger test: the browser UI has no component test runner, and the builder moved out of MeterGraph.tsx without a test. */
import { expect, test } from 'bun:test';
import { powerAxis, segPaths } from './graph';

test('gaps split segments and the area closes each one', () => {
  expect(segPaths([0, 50, null, 100, 100], 0, 100, 0)).toEqual(['M0 100L1 50M3 0L4 0', 'M0 100L0 100L1 50L1 100ZM3 100L3 0L4 0L4 100Z']);
});

test('a lone point is a dot and all-null draws nothing', () => {
  expect(segPaths([null, 30, null], 0, 60, 20)).toEqual(['M1 75h0', '']);
  expect(segPaths([null, null], 0, 60, 20)).toEqual(['', '']);
  expect(segPaths([], 5, 60, 20)).toEqual(['', '']);
});

test('x0 aligns a short series to the right edge; y uses the bottom', () => {
  expect(segPaths([20, 60], 8, 60, 20)[0]).toBe('M8 100L9 0');
  expect(segPaths([10], 3, 60, 20)[0]).toBe('M3 100h0');
});

test('the power axis includes a limit only up to 1.5 times the data top', () => {
  expect(powerAxis(0, null)).toEqual({ top: 10, line: null });
  expect(powerAxis(40, null)).toEqual({ top: 50, line: null });
  expect(powerAxis(40, 60)).toEqual({ top: 80, line: 60 });
  expect(powerAxis(40, 75)).toEqual({ top: 100, line: 75 });
  expect(powerAxis(40, 76)).toEqual({ top: 50, line: null });
  expect(powerAxis(40, 1500)).toEqual({ top: 50, line: null });
});
