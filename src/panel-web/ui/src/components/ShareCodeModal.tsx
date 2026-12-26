import React, { useMemo, useState } from 'react';
import { Check, Copy, Download, Share2, X } from 'lucide-react';
import { Config } from '../types';
import { decodeShareCode, encodeShareCode } from '../lib/shareCode';

interface ShareCodeModalProps {
  open: boolean;
  config: Config;
  wallpaperTitle: string;
  onClose: () => void;
  onApplyPatch: (patch: Partial<Config>, recipeName: string) => void;
}

export const ShareCodeModal: React.FC<ShareCodeModalProps> = ({
  open,
  config,
  wallpaperTitle,
  onClose,
  onApplyPatch,
}) => {
  const [tab, setTab] = useState<'export' | 'import'>('export');
  const [recipeName, setRecipeName] = useState('');
  const [copied, setCopied] = useState(false);
  const [importInput, setImportInput] = useState('');

  const shareCode = useMemo(
    () => encodeShareCode(config, recipeName || wallpaperTitle),
    [config, recipeName, wallpaperTitle]
  );

  const decoded = useMemo(() => {
    if (!importInput.trim()) return null;
    return decodeShareCode(importInput);
  }, [importInput]);

  if (!open) return null;

  const handleCopy = async () => {
    try {
      await navigator.clipboard.writeText(shareCode);
      setCopied(true);
      setTimeout(() => setCopied(false), 1800);
    } catch {
      // Fallback selection copy
      const ta = document.createElement('textarea');
      ta.value = shareCode;
      document.body.appendChild(ta);
      ta.select();
      document.execCommand('copy');
      document.body.removeChild(ta);
      setCopied(true);
      setTimeout(() => setCopied(false), 1800);
    }
  };

  return (
    <div className="modal-backdrop" onMouseDown={(e) => e.target === e.currentTarget && onClose()}>
      <div className="modal-card">
        <div className="row-between">
          <div className="row-gap" style={{ fontWeight: 650, fontSize: 14 }}>
            <Share2 size={16} color="var(--accent)" />
            <span>调色分享码</span>
          </div>
          <button type="button" className="f-btn f-btn-ghost f-btn-icon f-btn-sm" onClick={onClose}>
            <X size={15} />
          </button>
        </div>

        <div className="f-segmented">
          <button
            type="button"
            className={`f-seg-item${tab === 'export' ? ' active' : ''}`}
            onClick={() => setTab('export')}
          >
            生成分享码
          </button>
          <button
            type="button"
            className={`f-seg-item${tab === 'import' ? ' active' : ''}`}
            onClick={() => setTab('import')}
          >
            导入分享码
          </button>
        </div>

        {tab === 'export' ? (
          <div className="col-gap">
            <label className="col-gap" style={{ gap: 4 }}>
              <span className="hint-text">配方名称（可选，方便对方识别）</span>
              <input
                type="text"
                className="f-slider-input"
                style={{ width: '100%', height: 30, textAlign: 'left', padding: '0 10px' }}
                placeholder={wallpaperTitle || '例如：霓虹通透电影感'}
                value={recipeName}
                maxLength={24}
                onChange={(e) => setRecipeName(e.target.value)}
              />
            </label>

            <div className="col-gap" style={{ gap: 4 }}>
              <span className="hint-text">
                包含当前 HDR 亮度/对比/饱和度、阴影高光、白平衡、5 点曲线与 Bloom（不含本机 LUT 路径与私有蒙版）
              </span>
              <textarea className="f-textarea" readOnly value={shareCode} />
            </div>

            <div className="row-between">
              <span className="hint-text tabular">长度 {shareCode.length} 字符</span>
              <button type="button" className="f-btn f-btn-primary" onClick={handleCopy}>
                {copied ? <Check size={14} /> : <Copy size={14} />}
                {copied ? '已复制分享码' : '复制分享码'}
              </button>
            </div>
          </div>
        ) : (
          <div className="col-gap">
            <span className="hint-text">粘贴朋友或社区分享的 RTX1- 开头配方码，套用后支持 Ctrl+Z 撤销</span>
            <textarea
              className="f-textarea"
              placeholder="在此粘贴 RTX1-..."
              value={importInput}
              onChange={(e) => setImportInput(e.target.value)}
            />

            {decoded && 'error' in decoded && (
              <div
                style={{
                  padding: '8px 10px',
                  borderRadius: 7,
                  background: 'var(--danger-bg)',
                  color: 'var(--danger)',
                  fontSize: 12,
                }}
              >
                {decoded.error}
              </div>
            )}

            {decoded && !('error' in decoded) && (
              <div
                style={{
                  padding: '9px 11px',
                  borderRadius: 8,
                  background: 'var(--bg-surface-subtle)',
                  border: '1px solid var(--stroke-control)',
                }}
                className="col-gap"
              >
                <div className="row-between">
                  <span style={{ fontWeight: 600 }}>{decoded.name}</span>
                  <span className="badge green">校验通过</span>
                </div>
                <div style={{ display: 'flex', flexWrap: 'wrap', gap: 5 }}>
                  {decoded.summary.map((item) => (
                    <span key={item} className="badge">
                      {item}
                    </span>
                  ))}
                </div>
              </div>
            )}

            <div className="row-between" style={{ justifyContent: 'flex-end' }}>
              <button
                type="button"
                className="f-btn f-btn-primary"
                disabled={!decoded || 'error' in decoded}
                onClick={() => {
                  if (decoded && !('error' in decoded)) {
                    onApplyPatch(decoded.patch, decoded.name);
                    onClose();
                  }
                }}
              >
                <Download size={14} /> 套用此配方
              </button>
            </div>
          </div>
        )}
      </div>
    </div>
  );
};
