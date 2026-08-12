/// <reference types="vite/client" />

interface ImportMetaEnv {
  readonly VITE_API_BASE_URL?: string;
  readonly VITE_API_PROXY_TARGET?: string;
  readonly VITE_MAP_API_PROXY_TARGET?: string;
  readonly VITE_MAP_ACTIVATION_API_PROXY_TARGET?: string;
  readonly VITE_MAP_AUTHORING_API_PROXY_TARGET?: string;
  readonly VITE_MAP_VALIDATE_URL?: string;
  readonly VITE_POLL_INTERVAL_MS?: string;
  readonly VITE_UI_MAP_URL?: string;
}

interface ImportMeta {
  readonly env: ImportMetaEnv;
}
