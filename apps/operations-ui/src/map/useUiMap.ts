import { useCallback, useEffect, useRef, useState } from "react";
import { loadUiMap, RuntimeMapNotFoundError } from "./loadUiMap";
import type { LoadedUiMap } from "./types";

export function useUiMap() {
  const [loadedMap, setLoadedMap] = useState<LoadedUiMap | null>(null);
  const [loading, setLoading] = useState(true);
  const [empty, setEmpty] = useState(false);
  const [error, setError] = useState<string | null>(null);
  const activeController = useRef<AbortController | null>(null);

  const refresh = useCallback(async () => {
    activeController.current?.abort();
    const controller = new AbortController();
    activeController.current = controller;
    setLoading(true);
    setEmpty(false);
    setError(null);
    try {
      setLoadedMap(await loadUiMap(controller.signal));
    } catch (reason) {
      if (!controller.signal.aborted) {
        setLoadedMap(null);
        if (reason instanceof RuntimeMapNotFoundError) {
          setEmpty(true);
          setError(null);
        } else {
          setError(reason instanceof Error ? reason.message : "地图加载失败");
        }
      }
    } finally {
      if (!controller.signal.aborted) setLoading(false);
    }
  }, []);

  useEffect(() => {
    void refresh();
    return () => activeController.current?.abort();
  }, [refresh]);

  return { loadedMap, loading, empty, error, refresh };
}
