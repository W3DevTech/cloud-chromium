// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

// The Spaces the page offers, in their fixed order, and the made-up content
// the preview shows for each. The accounts and pages exist in the preview only.

import {SpaceTemplate} from './cloud_chrome_onboarding.mojom-webui.js';

export interface SpaceInfo {
  id: SpaceTemplate;
  // Stable name for data-key attributes.
  key: string;
  name: string;
  hint: string;
  tint: string;
  wash: string;
  strong: string;
  url: string;
  page: string;
  who: string;
  others: string[];
  pins: Array<[string, string]>;
}

export const SPACES: SpaceInfo[] = [
  {
    id: SpaceTemplate.kPersonal,
    key: 'personal',
    name: 'Personal',
    hint: 'Mail, plans and everyday browsing',
    tint: '#d3e3fd',
    wash: '#eef4ff',
    strong: '#2f5bd3',
    url: 'mail.example',
    page: 'Inbox',
    who: 'you@home.example',
    others: ['Trail map', 'Recipes'],
    pins: [['M', '#b3362c'], ['C', '#2f5bd3'], ['U', '#1f6b45']],
  },
  {
    id: SpaceTemplate.kWork,
    key: 'work',
    name: 'Work',
    hint: 'Company accounts and documents',
    tint: '#d5e8dc',
    wash: '#eef6f1',
    strong: '#1f6b45',
    url: 'mail.example',
    page: 'Work inbox',
    who: 'you@company.example',
    others: ['Team board', 'Roadmap'],
    pins: [['M', '#b3362c'], ['D', '#12667a'], ['H', '#5a41a8']],
  },
  {
    id: SpaceTemplate.kStudy,
    key: 'study',
    name: 'Study',
    hint: 'Courses, research and notes',
    tint: '#f1e2c6',
    wash: '#faf4e8',
    strong: '#8a5a10',
    url: 'library.example',
    page: 'Reading list',
    who: 'you@school.example',
    others: ['Lecture notes', 'Citations'],
    pins: [['L', '#8a5a10'], ['D', '#12667a']],
  },
  {
    id: SpaceTemplate.kSideProject,
    key: 'side_project',
    name: 'Side project',
    hint: 'Code, docs and dashboards',
    tint: '#e2dcf5',
    wash: '#f4f2fc',
    strong: '#5a41a8',
    url: 'code.example',
    page: 'Pull requests',
    who: 'you@project.example',
    others: ['Docs', 'Deploy log'],
    pins: [['K', '#141a2a'], ['D', '#12667a']],
  },
];

// Nothing is chosen until the person chooses it.
export const DEFAULT_CHOSEN: SpaceTemplate[] = [];

// Shown in the preview while nothing is chosen.
export const EXAMPLE_SPACES: SpaceTemplate[] =
    [SpaceTemplate.kPersonal, SpaceTemplate.kWork];
