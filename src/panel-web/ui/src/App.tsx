import React, { useCallback, useEffect, useMemo, useRef, useState } from 'react';
import {
  BrushToolState,
  Config,
  HdrRegion,
  HostState,
  MASK_RAW_BYTES,
  MaskCreateKind,
  MaskEditTarget,
  MAX_REGIONS,
  StudioInspectorTab,
  ThemeMode,
  WandToolState,
} from './types';
import {
  apiUrl,
  BridgeEvent,
  createMockState,
  encodeMaskBase64,
  fetchLutText,
  fetchMaskBinary,
  isWebViewHost,
  sendBridge,
  subscribeBridge,
} from './lib/bridge';
import { StylePreset } from './lib/presets';
import {
  clamp,
  createDefaultRegion,
  defaultDiamondPts,
  maskHasInk,
  parseCubeLut,
  ParsedCubeLut,
} from './lib/hdrMath';
import { CompactView } from './components/CompactView';
import { ShareCodeModal } from './components/ShareCodeModal';
import { StudioView } from './components/StudioView';

const MAX_UNDO = 50;

function cloneConfig(c: Config): Config {
  return {
    ...c,
    curvePoints: [...c.curvePoints] as [number, number, number, number, number],
    regions: c.regions.map((r) => ({ ...r, pts: r.pts ? r.pts.map((p) => ({ ...p })) : [] })),
  };
}

export const App: React.FC = () => {
  const [state, setState] = useState<HostState>(() => createMockState());
  const [hostHydrated, setHostHydrated] = useState<boolean>(() => !isWebViewHost());
  const [maskBuf, setMaskBuf] = useState<Uint8Array>(() => new Uint8Array(MASK_RAW_BYTES));
  const [maskRevision, setMaskRevision] = useState(0);
  const [parsedLut, setParsedLut] = useState<ParsedCubeLut | null>(null);
  const [toast, setToast] = useState<string | null>(null);
  const [toastClosing, setToastClosing] = useState(false);

  const [inspectorTab, setInspectorTab] = useState<StudioInspectorTab>('grade');
  const [maskTarget, setMaskTarget] = useState<MaskEditTarget>('none');
  const [activeRegionIdx, setActiveRegionIdx] = useState(0);
  const [eyedropperActive, setEyedropperActive] = useState(false);
  const [compareOriginal, setCompareOriginal] = useState(false);
  const [showRedOverlay, setShowRedOverlay] = useState(false);
  const [shareModalOpen, setShareModalOpen] = useState(false);

  const [brushTool, setBrushTool] = useState<BrushToolState>({
    mode: 1,
    radius: 22,
    feather: 0.55,
  });
  const [wandTool, setWandTool] = useState<WandToolState>({
    target: 1,
    tolerance: 22,
    contiguous: true,
    feather: 2,
  });

  // 50-step Undo / Redo stack for Config
  const undoStackRef = useRef<Config[]>([]);
  const redoStackRef = useRef<Config[]>([]);
  const [undoMeta, setUndoMeta] = useState({ canUndo: false, canRedo: false });
  const dragSnapshotRef = useRef<Config | null>(null);
  const studioStashRef = useRef<Config | null>(null);
  const liveSaveTimerRef = useRef<number | null>(null);
  const liveSaveLastMsRef = useRef<number>(0);
  const pendingLiveRef = useRef<{
    config: Config;
    saveToWallpaper: boolean;
    wallpaperId: string;
  } | null>(null);
  const toastTimerRef = useRef<number | null>(null);
  const toastExitRef = useRef<number | null>(null);
  const uiPaintedSentRef = useRef(false);
  const compareActiveRef = useRef(false);
  const stateRef = useRef(state);
  stateRef.current = state;

  const showToast = useCallback((msg: string) => {
    setToast(msg);
    setToastClosing(false);
    if (toastTimerRef.current) window.clearTimeout(toastTimerRef.current);
    if (toastExitRef.current) window.clearTimeout(toastExitRef.current);
    toastTimerRef.current = window.setTimeout(() => {
      setToastClosing(true);
      toastExitRef.current = window.setTimeout(() => {
        setToast(null);
        setToastClosing(false);
      }, 175);
    }, 2400);
  }, []);

  const syncUndoMeta = useCallback(() => {
    setUndoMeta({
      canUndo: undoStackRef.current.length > 0,
      canRedo: redoStackRef.current.length > 0,
    });
  }, []);

  const pushUndoSnapshot = useCallback(
    (snap: Config) => {
      undoStackRef.current.push(cloneConfig(snap));
      if (undoStackRef.current.length > MAX_UNDO) undoStackRef.current.shift();
      redoStackRef.current = [];
      syncUndoMeta();
    },
    [syncUndoMeta]
  );

  // Subscribe to native C++ WebView2 host messages
  useEffect(() => {
    const unsub = subscribeBridge((ev: BridgeEvent) => {
      if (ev.type === 'state') {
        setState(ev);
        setHostHydrated(true);
      } else if (ev.type === 'toast') {
        showToast(ev.message);
      } else if (ev.type === 'themeChanged') {
        setState((prev) => ({
          ...prev,
          systemDark: ev.systemDark,
          uiPrefs: {
            ...prev.uiPrefs,
            theme:
              ev.theme === 'dark' || ev.theme === 'light' || ev.theme === 'system'
                ? ev.theme
                : prev.uiPrefs.theme,
          },
        }));
      } else if (ev.type === 'compareChanged') {
        const next = Boolean(ev.active ?? ev.compareActive);
        compareActiveRef.current = next;
        setCompareOriginal(next);
      } else if (ev.type === 'overlayClosed') {
        if (ev.message) showToast(ev.message);
      } else if (ev.type === 'error') {
        showToast(`错误：${ev.error}`);
      }
    });
    sendBridge('ready');
    return unsub;
  }, [showToast]);

  // Notify native Win11 layered splash to smoothly dissolve only AFTER React
  // has hydrated and Chromium has painted the first live frame of the workspace.
  useEffect(() => {
    if (!hostHydrated || uiPaintedSentRef.current) return;
    uiPaintedSentRef.current = true;
    let raf2 = 0;
    const raf1 = window.requestAnimationFrame(() => {
      raf2 = window.requestAnimationFrame(() => {
        sendBridge('uiPainted');
      });
    });
    return () => {
      window.cancelAnimationFrame(raf1);
      if (raf2) window.cancelAnimationFrame(raf2);
    };
  }, [hostHydrated]);

  // Fetch RG8 brush mask whenever host maskRev changes. hasProfile is part of
  // the key so clearing/saving a profile (which may swap between the global and
  // per-wallpaper .rhm files with the same rev) always refetches the matching
  // brush mask.
  useEffect(() => {
    let cancelled = false;
    fetchMaskBinary(state.maskRev).then((buf) => {
      if (!cancelled) {
        setMaskBuf(buf);
        setMaskRevision((r) => r + 1);
      }
    });
    return () => {
      cancelled = true;
    };
  }, [state.maskRev, state.wallpaper.id, state.wallpaper.hasProfile]);

  // Fetch and parse .cube 3D LUT when lutPath changes
  useEffect(() => {
    let cancelled = false;
    if (!state.config.lutPath) {
      setParsedLut(null);
      return;
    }
    fetchLutText(state.config.lutPath).then((text) => {
      if (!cancelled) {
        setParsedLut(text ? parseCubeLut(text) : null);
      }
    });
    return () => {
      cancelled = true;
    };
  }, [state.config.lutPath]);

  // Keep activeRegionIdx within bounds
  useEffect(() => {
    if (state.config.regions.length === 0) {
      if (maskTarget === 'layer') setMaskTarget('none');
      setActiveRegionIdx(-1);
    } else if (activeRegionIdx < 0 || activeRegionIdx >= state.config.regions.length) {
      setActiveRegionIdx(state.config.regions.length - 1);
    }
  }, [state.config.regions.length, activeRegionIdx, maskTarget]);

  // Ghost Drag native window alpha
  const handleDragStateChange = useCallback((dragging: boolean) => {
    if (dragging) {
      if (!dragSnapshotRef.current) {
        dragSnapshotRef.current = cloneConfig(stateRef.current.config);
      }
      if (stateRef.current.uiPrefs.ghostDrag) {
        sendBridge('setGhostAlpha', { active: true, alpha: 84 });
      }
    } else {
      sendBridge('setGhostAlpha', { active: false, alpha: 255 });
    }
  }, []);

  // Core config update with leading+trailing throttled live write (16ms ~60Hz)
  // so dragging any slider, tone curve node, or mask geometry updates the live
  // wallpaper continuously instead of waiting for pointer release.
  const patchConfig = useCallback(
    (patch: Partial<Config>, opts?: { commit?: boolean; saveToWallpaper?: boolean }) => {
      const commit = Boolean(opts?.commit);
      const saveToWallpaper = opts?.saveToWallpaper ?? stateRef.current.wallpaper.hasProfile;
      const beforeSnap = dragSnapshotRef.current ?? stateRef.current.config;

      const nextCfg: Config = { ...stateRef.current.config, ...patch };
      const nextHasProfile =
        saveToWallpaper && stateRef.current.wallpaper.id
          ? true
          : stateRef.current.wallpaper.hasProfile;
      stateRef.current = {
        ...stateRef.current,
        wallpaper: { ...stateRef.current.wallpaper, hasProfile: nextHasProfile },
        config: nextCfg,
      };
      setState((prev) => ({
        ...prev,
        wallpaper: {
          ...prev.wallpaper,
          hasProfile: saveToWallpaper && prev.wallpaper.id ? true : prev.wallpaper.hasProfile,
        },
        config: nextCfg,
      }));

      if (commit) {
        pushUndoSnapshot(beforeSnap);
        dragSnapshotRef.current = null;
        pendingLiveRef.current = null;
        if (liveSaveTimerRef.current) {
          window.clearTimeout(liveSaveTimerRef.current);
          liveSaveTimerRef.current = null;
        }
        liveSaveLastMsRef.current = performance.now();
        sendBridge('setConfig', {
          config: nextCfg,
          saveToWallpaper,
          wallpaperId: stateRef.current.wallpaper.id,
        });
      } else {
        if (!dragSnapshotRef.current) {
          dragSnapshotRef.current = cloneConfig(beforeSnap);
        }
        pendingLiveRef.current = {
          config: nextCfg,
          saveToWallpaper,
          wallpaperId: stateRef.current.wallpaper.id,
        };
        const flushLive = () => {
          const pending = pendingLiveRef.current;
          if (!pending) return;
          pendingLiveRef.current = null;
          liveSaveLastMsRef.current = performance.now();
          sendBridge('setConfig', {
            config: pending.config,
            saveToWallpaper: pending.saveToWallpaper,
            wallpaperId: pending.wallpaperId,
            live: true,
          });
        };
        const elapsed = performance.now() - liveSaveLastMsRef.current;
        if (elapsed >= 16 && liveSaveTimerRef.current === null) {
          flushLive();
        } else if (liveSaveTimerRef.current === null) {
          const delay = Math.max(1, Math.ceil(16 - elapsed));
          liveSaveTimerRef.current = window.setTimeout(() => {
            liveSaveTimerRef.current = null;
            flushLive();
          }, delay);
        }
      }
    },
    [pushUndoSnapshot]
  );

  // Clear stashed studio config, queued live saves and undo history when
  // switching wallpaper or monitor so parameters from another wallpaper are
  // never restored or applied/saved onto the new one.
  useEffect(() => {
    studioStashRef.current = null;
    pendingLiveRef.current = null;
    dragSnapshotRef.current = null;
    if (liveSaveTimerRef.current !== null) {
      window.clearTimeout(liveSaveTimerRef.current);
      liveSaveTimerRef.current = null;
    }
    undoStackRef.current = [];
    redoStackRef.current = [];
    setUndoMeta({ canUndo: false, canRedo: false });
  }, [state.wallpaper.id, state.activeMonitor]);

  // Apply a Compact-mode style preset while stashing the pre-preset Studio
  // parameters in memory so opening Studio restores them seamlessly.
  const handleApplyCompactPreset = useCallback(
    (preset: StylePreset) => {
      if (!studioStashRef.current) {
        studioStashRef.current = cloneConfig(stateRef.current.config);
      }
      patchConfig({ hdrEnabled: true, ...preset.patch }, { commit: true });
      showToast(`已应用「${preset.name}」，不影响专业台参数`);
    },
    [patchConfig, showToast]
  );

  // Opening Studio restores stashed pre-preset parameters (if user tried a
  // Compact preset earlier in this session) before switching window mode.
  const handleOpenStudio = useCallback(() => {
    const stashed = studioStashRef.current;
    if (stashed) {
      studioStashRef.current = null;
      const restored: Config = {
        ...stashed,
        hdrEnabled: stateRef.current.config.hdrEnabled,
      };
      const saveToWallpaper = stateRef.current.wallpaper.hasProfile;
      stateRef.current = { ...stateRef.current, config: restored };
      setState((prev) => ({ ...prev, config: restored }));
      sendBridge('setConfig', {
        config: restored,
        saveToWallpaper,
        wallpaperId: stateRef.current.wallpaper.id,
      });
      showToast('已恢复专业台参数');
    }
    sendBridge('setWindowMode', { mode: 'studio' });
  }, [showToast]);

  // Undo / Redo handlers
  const handleUndo = useCallback(() => {
    const prev = undoStackRef.current.pop();
    if (!prev) return;
    redoStackRef.current.push(cloneConfig(stateRef.current.config));
    syncUndoMeta();
    setState((s) => ({ ...s, config: prev }));
    sendBridge('setConfig', {
      config: prev,
      saveToWallpaper: stateRef.current.wallpaper.hasProfile,
      wallpaperId: stateRef.current.wallpaper.id,
    });
    showToast('已撤销上一步调整');
  }, [syncUndoMeta, showToast]);

  const handleRedo = useCallback(() => {
    const next = redoStackRef.current.pop();
    if (!next) return;
    undoStackRef.current.push(cloneConfig(stateRef.current.config));
    syncUndoMeta();
    setState((s) => ({ ...s, config: next }));
    sendBridge('setConfig', {
      config: next,
      saveToWallpaper: stateRef.current.wallpaper.hasProfile,
      wallpaperId: stateRef.current.wallpaper.id,
    });
    showToast('已重做调整');
  }, [syncUndoMeta, showToast]);

  // Unified zero-latency Before/After original comparison (Compact + Studio)
  const handleCompareHold = useCallback((active: boolean) => {
    if (compareActiveRef.current === active) return;
    compareActiveRef.current = active;
    setCompareOriginal(active);
    sendBridge('setCompare', { active });
  }, []);

  // Safety net: always release compare bypass if window blurs or hides
  useEffect(() => {
    const release = () => {
      if (compareActiveRef.current) handleCompareHold(false);
    };
    const onVis = () => {
      if (document.hidden) release();
    };
    window.addEventListener('blur', release);
    document.addEventListener('visibilitychange', onVis);
    return () => {
      window.removeEventListener('blur', release);
      document.removeEventListener('visibilitychange', onVis);
    };
  }, [handleCompareHold]);

  // Auto-select an active mask target when opening the Masks tab (Lightroom workflow)
  const handleSetInspectorTab = useCallback((tab: StudioInspectorTab) => {
    setInspectorTab(tab);
    if (tab === 'masks') {
      const cfg = stateRef.current.config;
      if (cfg.regions.length > 0) {
        setMaskTarget((cur) => (cur === 'none' ? 'layer' : cur));
      } else if (cfg.regionBrushEnabled || stateRef.current.maskHasInk) {
        setMaskTarget((cur) => (cur === 'none' ? 'brush' : cur));
      }
    }
  }, []);

  // Mask layer operations
  const handleCreateMask = useCallback(
    (kind: MaskCreateKind) => {
      setInspectorTab('masks');
      const defaultMode: 0 | 1 = stateRef.current.config.regionBaseHdr ? 1 : 0;
      if (kind === 'brush') {
        patchConfig({ regionEnabled: true, regionBrushEnabled: true }, { commit: true, saveToWallpaper: true });
        setBrushTool((prev) => (prev.mode === 2 ? prev : { ...prev, mode: defaultMode }));
        setMaskTarget('brush');
        return;
      }
      if (kind === 'wand') {
        patchConfig({ regionEnabled: true, regionBrushEnabled: true }, { commit: true, saveToWallpaper: true });
        setWandTool((prev) => (prev.target === 2 ? prev : { ...prev, target: defaultMode }));
        setMaskTarget('wand');
        return;
      }
      const curRegs = stateRef.current.config.regions;
      if (curRegs.length >= MAX_REGIONS) {
        showToast(`最多支持 ${MAX_REGIONS} 个几何/范围蒙版`);
        return;
      }
      let nextReg: HdrRegion;
      switch (kind) {
        case 'gradient':
          nextReg = createDefaultRegion({ mode: defaultMode, shape: 2, x: 0.5, y: 0.12, w: 0.5, h: 0.86, feather: 0 });
          break;
        case 'radial':
          nextReg = createDefaultRegion({ mode: defaultMode, shape: 1, x: 0.25, y: 0.2, w: 0.5, h: 0.6, feather: 6 });
          break;
        case 'polygon':
          nextReg = createDefaultRegion({ mode: defaultMode, shape: 3, pts: defaultDiamondPts(0.24, 0.18, 0.52, 0.64), feather: 3 });
          break;
        case 'colorRange':
          nextReg = createDefaultRegion({
            mode: defaultMode,
            shape: 0,
            x: 0,
            y: 0,
            w: 1,
            h: 1,
            feather: 0,
            hueEnabled: true,
            hueCenter: 200,
            hueRange: 35,
          });
          break;
        case 'lumaRange':
          nextReg = createDefaultRegion({
            mode: defaultMode,
            shape: 0,
            x: 0,
            y: 0,
            w: 1,
            h: 1,
            feather: 0,
            lumaMin: 55,
          });
          break;
        default:
          nextReg = createDefaultRegion({ mode: defaultMode, shape: 0, x: 0.25, y: 0.2, w: 0.5, h: 0.6, feather: 3 });
      }
      const nextRegions = [...curRegs, nextReg];
      patchConfig({ regionEnabled: true, regions: nextRegions }, { commit: true, saveToWallpaper: true });
      setActiveRegionIdx(nextRegions.length - 1);
      setMaskTarget('layer');
    },
    [patchConfig, showToast]
  );

  const handleUpdateRegion = useCallback(
    (idx: number, patch: Partial<HdrRegion>, commit = false) => {
      const regs = stateRef.current.config.regions;
      if (idx < 0 || idx >= regs.length) return;
      const nextRegs = regs.map((r, i) => (i === idx ? { ...r, ...patch } : r));
      patchConfig({ regions: nextRegs }, { commit, saveToWallpaper: true });
    },
    [patchConfig]
  );

  const handleDeleteRegion = useCallback(
    (idx: number) => {
      const regs = stateRef.current.config.regions;
      if (idx < 0 || idx >= regs.length) return;
      const nextRegs = regs.filter((_, i) => i !== idx);
      const nextEnabled = nextRegs.length > 0 || stateRef.current.config.regionBrushEnabled;
      patchConfig(
        { regions: nextRegs, regionEnabled: nextEnabled ? stateRef.current.config.regionEnabled : false },
        { commit: true, saveToWallpaper: true }
      );
      if (nextRegs.length === 0) setMaskTarget('none');
      else setActiveRegionIdx(Math.min(idx, nextRegs.length - 1));
    },
    [patchConfig]
  );

  const handleDuplicateRegion = useCallback(
    (idx: number) => {
      const regs = stateRef.current.config.regions;
      if (idx < 0 || idx >= regs.length || regs.length >= MAX_REGIONS) return;
      const src = regs[idx];
      const copy: HdrRegion = {
        ...src,
        x: clamp(src.x + 0.03, 0, 0.9),
        y: clamp(src.y + 0.03, 0, 0.9),
        pts: src.pts ? src.pts.map((p) => ({ x: clamp(p.x + 0.03, 0, 1), y: clamp(p.y + 0.03, 0, 1) })) : [],
      };
      const nextRegs = [...regs, copy];
      patchConfig({ regions: nextRegs }, { commit: true, saveToWallpaper: true });
      setActiveRegionIdx(nextRegs.length - 1);
    },
    [patchConfig]
  );

  const handleReorderRegion = useCallback(
    (fromIdx: number, toIdx: number) => {
      const regs = [...stateRef.current.config.regions];
      if (fromIdx < 0 || fromIdx >= regs.length || toIdx < 0 || toIdx >= regs.length) return;
      const [moved] = regs.splice(fromIdx, 1);
      regs.splice(toIdx, 0, moved);
      patchConfig({ regions: regs }, { commit: true, saveToWallpaper: true });
      setActiveRegionIdx(toIdx);
      showToast('已更新蒙版叠加顺序');
    },
    [patchConfig, showToast]
  );

  const handleClearAllMasks = useCallback(() => {
    const emptyBuf = new Uint8Array(MASK_RAW_BYTES);
    setMaskBuf(emptyBuf);
    setMaskRevision((r) => r + 1);
    setMaskTarget('none');
    setActiveRegionIdx(-1);
    sendBridge('clearMask', { channels: 3 });
    patchConfig(
      { regions: [], regionBrushEnabled: false, regionEnabled: false },
      { commit: true, saveToWallpaper: true }
    );
    showToast('已清空全部蒙版（0 层）');
  }, [patchConfig, showToast]);

  const handleBrushStrokePreview = useCallback((nextBuf: Uint8Array) => {
    setMaskBuf(nextBuf);
    setMaskRevision((r) => r + 1);
  }, []);

  const handleBrushStrokeCommit = useCallback((nextBuf: Uint8Array) => {
    setMaskBuf(nextBuf);
    setMaskRevision((r) => r + 1);
    sendBridge('updateMask', {
      dataBase64: encodeMaskBase64(nextBuf),
      enableBrush: true,
    });
  }, []);

  const handleWandClick = useCallback(
    (nx: number, ny: number) => {
      sendBridge('magicWand', {
        nx,
        ny,
        target: wandTool.target,
        tolerance: wandTool.tolerance,
        contiguous: wandTool.contiguous,
        feather: wandTool.feather,
      });
    },
    [wandTool]
  );

  // Global PS / Lightroom Keyboard Shortcuts
  useEffect(() => {
    const onKeyDown = (e: KeyboardEvent) => {
      const tag = (e.target as HTMLElement | null)?.tagName;
      if (tag === 'INPUT' || tag === 'TEXTAREA') return;

      // Undo / Redo
      if ((e.ctrlKey || e.metaKey) && e.key.toLowerCase() === 'z') {
        e.preventDefault();
        if (e.shiftKey) handleRedo();
        else handleUndo();
        return;
      }
      if ((e.ctrlKey || e.metaKey) && e.key.toLowerCase() === 'y') {
        e.preventDefault();
        handleRedo();
        return;
      }

      // Hold '\' for Before/After original comparison (both Compact and Studio)
      if (e.key === '\\' && !e.repeat) {
        e.preventDefault();
        handleCompareHold(true);
        return;
      }

      // 'O' toggles Lightroom ruby red mask overlay
      if (!e.ctrlKey && !e.altKey && !e.shiftKey && e.key.toLowerCase() === 'o') {
        e.preventDefault();
        setShowRedOverlay((v) => !v);
        return;
      }

      // '[' and ']' resize brush
      if (e.key === '[') {
        setBrushTool((b) => ({ ...b, radius: clamp(b.radius - 3, 6, 64) }));
        return;
      }
      if (e.key === ']') {
        setBrushTool((b) => ({ ...b, radius: clamp(b.radius + 3, 6, 64) }));
        return;
      }

      // Escape exits eyedropper / modal
      if (e.key === 'Escape') {
        if (shareModalOpen) setShareModalOpen(false);
        else if (eyedropperActive) setEyedropperActive(false);
        return;
      }

      // Studio Mask Creation Shortcuts (K/W/M/Shift+M/R/P/Shift+J/Shift+Q)
      if (stateRef.current.uiPrefs.mode === 'studio' && !e.ctrlKey && !e.altKey) {
        const k = e.key.toLowerCase();
        if (!e.shiftKey && k === 'k') { e.preventDefault(); handleCreateMask('brush'); }
        else if (!e.shiftKey && k === 'w') { e.preventDefault(); handleCreateMask('wand'); }
        else if (!e.shiftKey && k === 'm') { e.preventDefault(); handleCreateMask('gradient'); }
        else if (e.shiftKey && k === 'm') { e.preventDefault(); handleCreateMask('radial'); }
        else if (!e.shiftKey && k === 'r') { e.preventDefault(); handleCreateMask('rect'); }
        else if (!e.shiftKey && k === 'p') { e.preventDefault(); handleCreateMask('polygon'); }
        else if (e.shiftKey && k === 'j') { e.preventDefault(); handleCreateMask('colorRange'); }
        else if (e.shiftKey && k === 'q') { e.preventDefault(); handleCreateMask('lumaRange'); }
        else if (e.key === 'Delete' && inspectorTab === 'masks' && maskTarget === 'layer' && activeRegionIdx >= 0) {
          e.preventDefault();
          handleDeleteRegion(activeRegionIdx);
        }
      }
    };

    const onKeyUp = (e: KeyboardEvent) => {
      if (e.key === '\\') {
        handleCompareHold(false);
      }
    };

    window.addEventListener('keydown', onKeyDown);
    window.addEventListener('keyup', onKeyUp);
    return () => {
      window.removeEventListener('keydown', onKeyDown);
      window.removeEventListener('keyup', onKeyUp);
    };
  }, [
    handleUndo,
    handleRedo,
    handleCompareHold,
    handleCreateMask,
    handleDeleteRegion,
    shareModalOpen,
    eyedropperActive,
    inspectorTab,
    maskTarget,
    activeRegionIdx,
  ]);

  const effectiveDark =
    state.uiPrefs.theme === 'dark'
      ? true
      : state.uiPrefs.theme === 'light'
      ? false
      : state.systemDark;

  const previewUrl = useMemo(() => {
    if (!isWebViewHost()) return null;
    if (!state.wallpaper.hasPreview) return null;
    return apiUrl(`/api/preview?rev=${state.wallpaper.previewRev}`);
  }, [state.wallpaper.hasPreview, state.wallpaper.previewRev]);

  const hasInk = useMemo(() => state.maskHasInk || maskHasInk(maskBuf), [state.maskHasInk, maskBuf]);

  const handleSetTheme = (theme: ThemeMode) => {
    sendBridge('setUiPrefs', { theme });
  };
  const handleSetGhostDrag = (ghostDrag: boolean) => {
    sendBridge('setUiPrefs', { ghostDrag });
  };

  return (
    <div className={`app-root${hostHydrated ? ' app-ready' : ''}`} data-theme={effectiveDark ? 'dark' : 'light'}>
      {!hostHydrated ? (
        <div className="w11-boot">
          <div className="w11-boot-badge">HDR</div>
          <div className="w11-boot-title">
            <span className="w11-boot-name">RTX HDR</span>
            <span className="w11-boot-ver">v{state.version}</span>
          </div>
          <svg className="w11-ring" viewBox="0 0 34 34" aria-label="正在加载">
            <circle className="w11-ring-track" cx="17" cy="17" r="14" />
            <circle className="w11-ring-arc" cx="17" cy="17" r="14" />
          </svg>
          <span className="w11-boot-hint">正在加载工作台…</span>
        </div>
      ) : state.uiPrefs.mode === 'compact' ? (
        <CompactView
          key="mode-compact"
          state={state}
          comparing={compareOriginal}
          onCompareHold={handleCompareHold}
          onPatchConfig={patchConfig}
          onApplyPreset={handleApplyCompactPreset}
          onSelectMonitor={(index) => sendBridge('selectMonitor', { index })}
          onSetWallpaperHdr={(enabled) => sendBridge('setWallpaperHdr', { enabled })}
          onOpenStudio={handleOpenStudio}
          onOpenShareModal={() => setShareModalOpen(true)}
          onSetTheme={handleSetTheme}
          onSetGhostDrag={handleSetGhostDrag}
          onOpenDataDir={() => sendBridge('openDataDir')}
          onRunRepair={() => sendBridge('runRepair')}
          onDragStateChange={handleDragStateChange}
        />
      ) : (
        <StudioView
          key="mode-studio"
          state={state}
          previewUrl={previewUrl}
          maskBuf={maskBuf}
          maskRevision={maskRevision}
          hasBrushInk={hasInk}
          parsedLut={parsedLut}
          inspectorTab={inspectorTab}
          maskTarget={maskTarget}
          activeRegionIdx={activeRegionIdx}
          brushTool={brushTool}
          wandTool={wandTool}
          eyedropperActive={eyedropperActive}
          compareOriginal={compareOriginal}
          showRedOverlay={showRedOverlay}
          canUndo={undoMeta.canUndo}
          canRedo={undoMeta.canRedo}
          onUndo={handleUndo}
          onRedo={handleRedo}
          onSetInspectorTab={handleSetInspectorTab}
          onPatchConfig={patchConfig}
          onSelectMonitor={(index) => sendBridge('selectMonitor', { index })}
          onCopyToOtherMonitors={() => sendBridge('copyToOtherMonitors')}
          onSetWallpaperHdr={(enabled) => sendBridge('setWallpaperHdr', { enabled })}
          onSaveWallpaperProfile={() => sendBridge('saveWallpaperProfile')}
          onClearWallpaperProfile={() => sendBridge('clearWallpaperProfile')}
          onPickLutFile={() => sendBridge('pickLutFile')}
          onOpenCompact={() => sendBridge('setWindowMode', { mode: 'compact' })}
          onOpenShareModal={() => setShareModalOpen(true)}
          onSetTheme={handleSetTheme}
          onSetGhostDrag={handleSetGhostDrag}
          onOpenDataDir={() => sendBridge('openDataDir')}
          onRunRepair={() => sendBridge('runRepair')}
          onDragStateChange={handleDragStateChange}
          onCompareHold={handleCompareHold}
          onToggleRedOverlay={() => setShowRedOverlay((v) => !v)}
          onRefreshBackbuffer={() => sendBridge('captureBackbuffer')}
          onOpenNativeOverlay={(tool) => {
            const t =
              tool !== undefined
                ? tool
                : maskTarget === 'brush'
                ? 4
                : maskTarget === 'wand'
                ? 5
                : activeRegionIdx >= 0 && state.config.regions[activeRegionIdx]
                ? state.config.regions[activeRegionIdx].shape
                : 0;
            sendBridge('openOverlay', { tool: t });
          }}
          onCreateMask={handleCreateMask}
          onSelectRegion={(idx) => {
            setActiveRegionIdx(idx);
            setMaskTarget('layer');
          }}
          onSelectEditLayer={(idx) => {
            setActiveRegionIdx(idx);
            setMaskTarget('layer');
          }}
          onEnterBrushEdit={() => {
            patchConfig({ regionEnabled: true, regionBrushEnabled: true }, { commit: true, saveToWallpaper: true });
            setMaskTarget('brush');
          }}
          onEnterWandEdit={() => {
            patchConfig({ regionEnabled: true, regionBrushEnabled: true }, { commit: true, saveToWallpaper: true });
            setMaskTarget('wand');
          }}
          onUpdateRegion={handleUpdateRegion}
          onDeleteRegion={handleDeleteRegion}
          onDuplicateRegion={handleDuplicateRegion}
          onReorderRegion={handleReorderRegion}
          onClearAllMasks={handleClearAllMasks}
          onClearBrushChannels={(channels) => {
            sendBridge('clearMask', { channels });
            showToast('已清空手绘画笔通道');
          }}
          onBrushStrokePreview={handleBrushStrokePreview}
          onBrushStrokeCommit={handleBrushStrokeCommit}
          onWandClick={handleWandClick}
          onBrushToolChange={(p) => setBrushTool((b) => ({ ...b, ...p }))}
          onWandToolChange={(p) => setWandTool((w) => ({ ...w, ...p }))}
          onToggleEyedropper={() => setEyedropperActive((v) => !v)}
          onEyedropperPick={(hueDeg) => {
            setEyedropperActive(false);
            if (activeRegionIdx >= 0) {
              handleUpdateRegion(activeRegionIdx, { hueEnabled: true, hueCenter: hueDeg }, true);
              showToast(`已拾取目标色相：${hueDeg}°`);
            }
          }}
        />
      )}

      <ShareCodeModal
        open={shareModalOpen}
        config={state.config}
        wallpaperTitle={state.wallpaper.title}
        onClose={() => setShareModalOpen(false)}
        onApplyPatch={(patch, name) => {
          patchConfig(patch, { commit: true });
          showToast(`✓ 已套用分享配方：${name}`);
        }}
      />

      {toast && <div className={`toast-banner${toastClosing ? ' closing' : ''}`}>{toast}</div>}
    </div>
  );
};
