import React, { useEffect, useLayoutEffect, useRef, useState } from 'react';
import { ChevronRight } from 'lucide-react';
import { clamp } from '../lib/hdrMath';

/**
 * Keeps popovers, modals, and overlays mounted long enough to play their exit
 * animation smoothly before unmounting.
 */
export function useAnimatedMount(open: boolean, exitMs = 150): {
  mounted: boolean;
  closing: boolean;
} {
  const [mounted, setMounted] = useState(open);
  const [closing, setClosing] = useState(false);

  useEffect(() => {
    if (open) {
      setMounted(true);
      setClosing(false);
      return;
    }
    if (!mounted) return;
    setClosing(true);
    const t = window.setTimeout(() => {
      setMounted(false);
      setClosing(false);
    }, exitMs);
    return () => window.clearTimeout(t);
  }, [open, mounted, exitMs]);

  return { mounted, closing };
}

export interface FluentSliderProps {
  label: string;
  value: number;
  min: number;
  max: number;
  step?: number;
  defaultValue: number;
  unit?: string;
  disabled?: boolean;
  centerZero?: boolean;
  trackGradient?: string;
  formatValue?: (v: number) => string;
  parseInput?: (raw: string) => number | null;
  onChange: (v: number) => void;
  onCommit?: (v: number) => void;
  onDragStateChange?: (dragging: boolean) => void;
}

/**
 * PS / Lightroom precision slider:
 * - Click numeric value to type exact numbers (Enter commits, Esc cancels)
 * - Double-click label or track to reset to defaultValue
 * - Mouse wheel fine step (Shift = 5x)
 * - Ghost Drag hook (onDragStateChange) to turn native window translucent while dragging
 */
export const FluentSlider: React.FC<FluentSliderProps> = ({
  label,
  value,
  min,
  max,
  step = 1,
  defaultValue,
  unit = '',
  disabled = false,
  centerZero = false,
  trackGradient,
  formatValue,
  parseInput,
  onChange,
  onCommit,
  onDragStateChange,
}) => {
  const trackRef = useRef<HTMLDivElement>(null);
  const inputRef = useRef<HTMLInputElement>(null);
  const [dragging, setDragging] = useState(false);
  const [editing, setEditing] = useState(false);
  const [draft, setDraft] = useState('');
  const latestValRef = useRef(value);
  latestValRef.current = value;

  const snap = (raw: number): number => {
    const clamped = clamp(raw, min, max);
    const snapped = Math.round((clamped - min) / step) * step + min;
    const decimals = step < 1 ? Math.ceil(-Math.log10(step)) : 0;
    return Number(clamp(snapped, min, max).toFixed(decimals));
  };

  const valueFromClientX = (clientX: number): number => {
    const el = trackRef.current;
    if (!el) return value;
    const rect = el.getBoundingClientRect();
    if (rect.width <= 0) return value;
    const t = clamp((clientX - rect.left) / rect.width, 0, 1);
    return snap(min + t * (max - min));
  };

  const handlePointerDown = (e: React.PointerEvent<HTMLDivElement>) => {
    if (disabled || e.button !== 0) return;
    e.currentTarget.setPointerCapture(e.pointerId);
    setDragging(true);
    onDragStateChange?.(true);
    const next = valueFromClientX(e.clientX);
    latestValRef.current = next;
    onChange(next);
  };

  const handlePointerMove = (e: React.PointerEvent<HTMLDivElement>) => {
    if (!dragging || disabled) return;
    const next = valueFromClientX(e.clientX);
    if (next !== latestValRef.current) {
      latestValRef.current = next;
      onChange(next);
    }
  };

  const finishDrag = (e: React.PointerEvent<HTMLDivElement>) => {
    if (!dragging) return;
    try {
      e.currentTarget.releasePointerCapture(e.pointerId);
    } catch {
      // ignore if already released
    }
    setDragging(false);
    onDragStateChange?.(false);
    onCommit?.(latestValRef.current);
  };

  const handleWheel = (e: React.WheelEvent<HTMLDivElement>) => {
    if (disabled) return;
    e.preventDefault();
    const mult = e.shiftKey ? 5 : 1;
    const dir = e.deltaY < 0 ? 1 : -1;
    const next = snap(value + dir * step * mult);
    if (next !== value) {
      onChange(next);
      onCommit?.(next);
    }
  };

  const handleReset = () => {
    if (disabled) return;
    const next = snap(defaultValue);
    onChange(next);
    onCommit?.(next);
  };

  const openEdit = () => {
    if (disabled) return;
    const display = formatValue
      ? formatValue(value).replace(/[^0-9.\-+]/g, '')
      : String(value);
    setDraft(display);
    setEditing(true);
  };

  useEffect(() => {
    if (editing && inputRef.current) {
      inputRef.current.focus();
      inputRef.current.select();
    }
  }, [editing]);

  const commitDraft = () => {
    setEditing(false);
    const parsed = parseInput ? parseInput(draft) : Number(draft.trim());
    if (parsed !== null && Number.isFinite(parsed)) {
      const next = snap(parsed);
      onChange(next);
      onCommit?.(next);
    }
  };

  const frac = clamp((value - min) / Math.max(1e-6, max - min), 0, 1);
  const zeroFrac = clamp((0 - min) / Math.max(1e-6, max - min), 0, 1);
  const fillLeft = centerZero ? Math.min(frac, zeroFrac) * 100 : 0;
  const fillWidth = centerZero ? Math.abs(frac - zeroFrac) * 100 : frac * 100;

  const formatted = formatValue
    ? formatValue(value)
    : `${centerZero && value > 0 ? '+' : ''}${value}${unit}`;

  return (
    <div className={`f-slider-row${disabled ? ' disabled' : ''}`}>
      <div className="f-slider-header">
        <span
          className="f-slider-label"
          title="双击复位默认值 · 滚轮微调"
          onDoubleClick={handleReset}
        >
          {label}
        </span>
        {editing ? (
          <input
            ref={inputRef}
            className="f-slider-input"
            value={draft}
            onChange={(e) => setDraft(e.target.value)}
            onBlur={commitDraft}
            onKeyDown={(e) => {
              if (e.key === 'Enter') commitDraft();
              else if (e.key === 'Escape') setEditing(false);
            }}
          />
        ) : (
          <button
            type="button"
            className="f-slider-val-btn"
            title="点击输入精确数值 · 双击复位"
            onClick={openEdit}
            onDoubleClick={handleReset}
          >
            {formatted}
          </button>
        )}
      </div>

      <div
        ref={trackRef}
        className={`f-slider-track-wrap${dragging ? ' dragging' : ''}`}
        onPointerDown={handlePointerDown}
        onPointerMove={handlePointerMove}
        onPointerUp={finishDrag}
        onPointerCancel={finishDrag}
        onDoubleClick={handleReset}
        onWheel={handleWheel}
      >
        <div
          className="f-slider-track"
          style={trackGradient ? { background: trackGradient } : undefined}
        >
          {!trackGradient && (
            <div
              className="f-slider-fill"
              style={{ left: `${fillLeft}%`, width: `${fillWidth}%` }}
            />
          )}
        </div>
        {centerZero && (
          <div className="f-slider-zero-tick" style={{ left: `${zeroFrac * 100}%` }} />
        )}
        <div className="f-slider-thumb" style={{ left: `${frac * 100}%` }} />
      </div>
    </div>
  );
};

export interface FluentToggleProps {
  checked: boolean;
  onChange: (checked: boolean) => void;
  disabled?: boolean;
  hdrAccent?: boolean;
  small?: boolean;
  ariaLabel?: string;
}

export const FluentToggle: React.FC<FluentToggleProps> = ({
  checked,
  onChange,
  disabled,
  hdrAccent,
  small,
  ariaLabel,
}) => (
  <button
    type="button"
    role="switch"
    aria-checked={checked}
    aria-label={ariaLabel}
    disabled={disabled}
    className={`f-toggle${hdrAccent ? ' f-toggle-hdr' : ''}${small ? ' f-toggle-sm' : ''}`}
    onClick={() => !disabled && onChange(!checked)}
  />
);

export interface FluentSegmentedOption<T extends string | number> {
  value: T;
  label: React.ReactNode;
  title?: string;
}

export interface FluentSegmentedProps<T extends string | number> {
  value: T;
  options: FluentSegmentedOption<T>[];
  onChange: (value: T) => void;
  style?: React.CSSProperties;
  itemStyle?: React.CSSProperties;
}

/**
 * Win11 Fluent 2 segmented control with smoothly gliding active pill & accent bar.
 */
export function FluentSegmented<T extends string | number>({
  value,
  options,
  onChange,
  style,
  itemStyle,
}: FluentSegmentedProps<T>) {
  const wrapRef = useRef<HTMLDivElement>(null);
  const btnRefs = useRef<Array<HTMLButtonElement | null>>([]);
  const [pill, setPill] = useState<{ left: number; width: number; ready: boolean }>({
    left: 0,
    width: 0,
    ready: false,
  });

  const activeIdx = options.findIndex((o) => o.value === value);

  const measure = () => {
    const btn = activeIdx >= 0 ? btnRefs.current[activeIdx] : null;
    if (!btn) {
      setPill((p) => (p.ready ? { ...p, ready: false } : p));
      return;
    }
    const left = btn.offsetLeft;
    const width = btn.offsetWidth;
    setPill((p) =>
      p.left === left && p.width === width && p.ready ? p : { left, width, ready: width > 0 }
    );
  };

  useLayoutEffect(() => {
    measure();
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, [activeIdx, options.length]);

  useEffect(() => {
    const el = wrapRef.current;
    if (!el || typeof ResizeObserver === 'undefined') return;
    const ro = new ResizeObserver(() => measure());
    ro.observe(el);
    return () => ro.disconnect();
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, [activeIdx, options.length]);

  return (
    <div ref={wrapRef} className={`f-segmented${pill.ready ? ' has-pill' : ''}`} style={style}>
      {pill.ready && (
        <span
          className="f-seg-pill"
          aria-hidden="true"
          style={{
            width: pill.width,
            transform: `translateX(${pill.left}px)`,
          }}
        />
      )}
      {options.map((opt, idx) => (
        <button
          key={String(opt.value)}
          ref={(el) => {
            btnRefs.current[idx] = el;
          }}
          type="button"
          title={opt.title}
          className={`f-seg-item${opt.value === value ? ' active' : ''}`}
          style={itemStyle}
          onClick={() => onChange(opt.value)}
        >
          {opt.label}
        </button>
      ))}
    </div>
  );
}

export interface FluentAccordionProps {
  title: string;
  tier?: string;
  icon?: React.ReactNode;
  open: boolean;
  onToggle: () => void;
  rightSlot?: React.ReactNode;
  children: React.ReactNode;
}

export const FluentAccordion: React.FC<FluentAccordionProps> = ({
  title,
  tier,
  icon,
  open,
  onToggle,
  rightSlot,
  children,
}) => (
  <section className={`f-accordion${open ? ' open' : ''}`}>
    <div
      className="f-accordion-head"
      onClick={onToggle}
      role="button"
      tabIndex={0}
      aria-expanded={open}
      onKeyDown={(e) => {
        if (e.key === 'Enter' || e.key === ' ') {
          e.preventDefault();
          onToggle();
        }
      }}
    >
      <div className="f-accordion-head-left">
        <span className="f-accordion-chevron">
          <ChevronRight size={14} />
        </span>
        {icon}
        <span>{title}</span>
        {tier && <span className="f-accordion-tier">{tier}</span>}
      </div>
      {rightSlot && <div onClick={(e) => e.stopPropagation()}>{rightSlot}</div>}
    </div>
    <div className="f-accordion-collapse" aria-hidden={!open}>
      <div className="f-accordion-collapse-inner">
        <div className="f-accordion-body">{children}</div>
      </div>
    </div>
  </section>
);
