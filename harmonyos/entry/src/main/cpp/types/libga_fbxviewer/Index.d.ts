import { resourceManager } from '@kit.LocalizationKit';

export const initialize: (
  resources: resourceManager.ResourceManager,
  files: string,
  cache: string,
  agentMode?: string,
  agentSocket?: string,
  onQuit?: () => void
) => boolean;
export const shutdown: () => void;
export const setForeground: (foreground: boolean) => void;
export const surfaceCreated: (id: bigint) => void;
export const surfaceChanged: (id: bigint, width: number, height: number, density: number) => boolean;
export const surfaceDestroyed: (id: bigint) => void;
export const touch: (type: number, id: number, x: number, y: number) => void;
export const requestFrame: () => void;
