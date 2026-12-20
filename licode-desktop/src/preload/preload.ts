// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

// The only bridge between the sandboxed renderer and the main process: a
// fixed list of calls. The main process checks every one again.

import { contextBridge, ipcRenderer, IpcRendererEvent } from 'electron';

import type { LicodeBridge, Notification } from '../shared/protocol';

const bridge: LicodeBridge = {
  saveImage: (sessionId, imageId) => ipcRenderer.invoke('licode:saveImage', sessionId, imageId),
  request: (method, params) => ipcRenderer.invoke('licode:request', String(method), params ?? {}),
  onNotification: (callback) => {
    const listener = (_event: IpcRendererEvent, n: Notification) => callback(n);
    ipcRenderer.on('licode:notification', listener);
    return () => {
      ipcRenderer.removeListener('licode:notification', listener);
    };
  },
  chooseDirectory: (startAt?: string) => ipcRenderer.invoke('licode:chooseDirectory', typeof startAt === 'string' ? startAt : undefined),
  initialDirectory: () => ipcRenderer.invoke('licode:initialDirectory'),
  openExternal: (url) => ipcRenderer.invoke('licode:openExternal', String(url)),
  reconnect: () => ipcRenderer.invoke('licode:reconnect'),
  decoration: () => ipcRenderer.invoke('licode:decoration'),
  windowState: () => ipcRenderer.invoke('licode:windowState'),
  windowControl: (action) => ipcRenderer.invoke('licode:windowControl', String(action)),
  copyText: (text) => ipcRenderer.invoke('licode:copyText', String(text)),
  clipboardFiles: () => ipcRenderer.invoke('licode:clipboardFiles'),
  prepareDictation: () => ipcRenderer.invoke('licode:prepareDictation'),
  transcribeAudio: (audio) => ipcRenderer.invoke('licode:transcribeAudio', audio),
  userName: () => ipcRenderer.invoke('licode:userName'),
};

contextBridge.exposeInMainWorld('licode', Object.freeze(bridge));
