import { defineConfig, loadEnv } from "vite";
import react from "@vitejs/plugin-react";

export default defineConfig(({ mode }) => {
  const env = loadEnv(mode, ".", "");
  return {
    plugins: [react()],
    server: {
      port: 3000,
      proxy: {
        "/api/v1/map-runtime": {
          target:
            env.VITE_MAP_ACTIVATION_API_PROXY_TARGET ||
            "http://localhost:8086",
          changeOrigin: true
        },
        "/api/v1/maps/versions": {
          target:
            env.VITE_MAP_AUTHORING_API_PROXY_TARGET || "http://localhost:8085",
          changeOrigin: true
        },
        "/api/v1/maps": {
          target: env.VITE_MAP_API_PROXY_TARGET || "http://localhost:8084",
          changeOrigin: true
        },
        "/api": {
          target: env.VITE_API_PROXY_TARGET || "http://localhost:8080",
          changeOrigin: true
        }
      }
    }
  };
});
