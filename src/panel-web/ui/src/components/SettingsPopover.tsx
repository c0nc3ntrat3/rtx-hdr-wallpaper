import React, { useEffect, useRef } from 'react';
import { FolderOpen, Ghost, Monitor, Moon, Sun, Wrench } from 'lucide-react';
import { ThemeMode, UiPrefs } from '../types';
import { FluentToggle } from './FluentControls';

interface SettingsPopoverProps {
  open: boolean;
  onClose: () => void;
  uiPrefs: UiPrefs;
  version: string;
  proxyInstalled: boolean;
  weRunning: boolean;
  onSetTheme: (theme: ThemeMode) => void;
  onSetGhostDrag: (enabled: boolean) => void;
  onOpenDataDir: () => void;
  onRunRepair: () => void;
}

export const SettingsPopover: React.FC<SettingsPopoverProps> = ({
  open,
  onClose,
  uiPrefs,
  version,
  proxyInstalled,
  weRunning,
  onSetTheme,
  onSetGhostDrag,
  onOpenDataDir,
  onRunRepair,
}) => {
  const wrapRef = useRef<HTMLDivElement>(null);

  useEffect(() => {
    if (!open) return;
    const onDown = (e: MouseEvent) => {
      if (wrapRef.current && !wrapRef.current.contains(e.target as Node)) {
        onClose();
      }
    };
    window.addEventListener('mousedown', onDown);
    return () => window.removeEventListener('mousedown', onDown);
  }, [open, onClose]);

  if (!open) return null;

  return (
    <div ref={wrapRef} className="f-popover" style={{ minWidth: 272 }}>
      <div className="row-between">
        <span style={{ fontWeight: 600, fontSize: 13 }}>外观与偏好设置</span>
        <span className="badge">v{version}</span>
      </div>

      {/* Theme Mode */}
      <div className="col-gap" style={{ gap: 5 }}>
        <span className="section-label">主题模式（Win11 Fluent）</span>
        <div className="f-segmented">
          <button
            type="button"
            className={`f-seg-item${uiPrefs.theme === 'light' ? ' active' : ''}`}
            onClick={() => onSetTheme('light')}
          >
            <Sun size={13} /> 浅色
          </button>
          <button
            type="button"
            className={`f-seg-item${uiPrefs.theme === 'dark' ? ' active' : ''}`}
            onClick={() => onSetTheme('dark')}
          >
            <Moon size={13} /> 深色
          </button>
          <button
            type="button"
            className={`f-seg-item${uiPrefs.theme === 'system' ? ' active' : ''}`}
            onClick={() => onSetTheme('system')}
          >
            <Monitor size={13} /> 跟随系统
          </button>
        </div>
      </div>

      {/* Ghost Drag */}
      <div
        className="row-between"
        style={{
          padding: '8px 9px',
          borderRadius: 7,
          background: 'var(--bg-surface-subtle)',
          border: '1px solid var(--stroke-subtle)',
        }}
      >
        <div className="col-gap" style={{ gap: 2 }}>
          <div className="row-gap" style={{ fontSize: 12.5, fontWeight: 500 }}>
            <Ghost size={14} /> 幽灵拖拽防遮挡
          </div>
          <span className="hint-text">拖动滑块时窗口自动半透明看壁纸</span>
        </div>
        <FluentToggle
          checked={uiPrefs.ghostDrag}
          onChange={onSetGhostDrag}
          small
          ariaLabel="幽灵拖拽防遮挡"
        />
      </div>

      {/* Runtime health */}
      <div className="row-between" style={{ fontSize: 11.5, color: 'var(--text-secondary)', padding: '2px 2px' }}>
        <span className="row-gap">
          <span className={`status-dot ${proxyInstalled ? 'ok' : 'warn'}`} />
          DXGI 代理 {proxyInstalled ? '已就绪' : '未检测到'}
        </span>
        <span className="row-gap">
          <span className={`status-dot ${weRunning ? 'ok' : 'warn'}`} />
          WE {weRunning ? '运行中' : '未启动'}
        </span>
      </div>

      <div style={{ height: 1, background: 'var(--stroke-subtle)' }} />

      <div className="col-gap" style={{ gap: 4 }}>
        <button
          type="button"
          className="f-menu-item"
          onClick={() => {
            onOpenDataDir();
            onClose();
          }}
        >
          <span className="row-gap">
            <FolderOpen size={14} /> 打开配置与日志目录
          </span>
        </button>
        <button
          type="button"
          className="f-menu-item"
          onClick={() => {
            onRunRepair();
            onClose();
          }}
        >
          <span className="row-gap">
            <Wrench size={14} /> 修复 / 重新部署组件
          </span>
        </button>
      </div>
    </div>
  );
};
