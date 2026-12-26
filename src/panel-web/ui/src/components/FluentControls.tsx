import React, { useEffect, useRef, useState } from 'react';
import { ChevronDown, ChevronRight } from 'lucide-react';
import { clamp } from '../lib/hdrMath';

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
  <section className="f-accordion">
    <div className="f-accordion-head" onClick={onToggle} role="button" tabIndex={0}
         onKeyDown={(e) => { if (e.key === 'Enter' || e.key === ' ') { e.preventDefault(); onToggle(); } }}>
      <div className="f-accordion-head-left">
        {open ? <ChevronDown size={14} /> : <ChevronRight size={14} />}
        {icon}
        <span>{title}</span>
        {tier && <span className="f-accordion-tier">{tier}</span>}
      </div>
      {rightSlot && <div onClick={(e) => e.stopPropagation()}>{rightSlot}</div>}
    </div>
    {open && <div className="f-accordion-body">{children}</div>}
  </section>
);
