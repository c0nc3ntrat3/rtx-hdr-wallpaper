import React from 'react';
import ReactDOM from 'react-dom/client';
import './styles/fluent.css';
import { App } from './App';
import { sendBridge } from './lib/bridge';

function reportClientError(source: string, message: string, stack?: string) {
  try {
    sendBridge('clientError', {
      source,
      message: String(message || 'Unknown UI error').slice(0, 600),
      stack: String(stack || '').slice(0, 2400),
    });
  } catch {
    // ignore bridge errors during crash reporting
  }
}

window.addEventListener('error', (ev) => {
  const err = ev.error as Error | undefined;
  const msg = ev.message || err?.message || 'Unhandled window error';
  const loc = ev.filename ? `${ev.filename}:${ev.lineno}:${ev.colno}` : '';
  reportClientError('window.error', loc ? `${msg} (${loc})` : msg, err?.stack);
});

window.addEventListener('unhandledrejection', (ev) => {
  const reason = ev.reason;
  const msg = reason instanceof Error ? reason.message : String(reason ?? 'Unhandled promise rejection');
  const stack = reason instanceof Error ? reason.stack : undefined;
  reportClientError('unhandledrejection', msg, stack);
});

interface ErrorBoundaryState {
  hasError: boolean;
  message: string;
}

class RootErrorBoundary extends React.Component<
  { children: React.ReactNode },
  ErrorBoundaryState
> {
  state: ErrorBoundaryState = { hasError: false, message: '' };

  static getDerivedStateFromError(error: Error): ErrorBoundaryState {
    return { hasError: true, message: error?.message || String(error) };
  }

  componentDidCatch(error: Error, info: React.ErrorInfo) {
    const stack = [error?.stack || '', info?.componentStack || ''].filter(Boolean).join('\n');
    reportClientError('ReactErrorBoundary', error?.message || String(error), stack);
  }

  render() {
    if (this.state.hasError) {
      return (
        <div
          style={{
            minHeight: '100vh',
            display: 'flex',
            alignItems: 'center',
            justifyContent: 'center',
            padding: 24,
            background: '#18181b',
            color: '#f4f4f5',
            fontFamily: '"Segoe UI Variable Text", "Microsoft YaHei UI", sans-serif',
          }}
        >
          <div
            style={{
              maxWidth: 440,
              width: '100%',
              padding: 20,
              borderRadius: 12,
              background: '#27272a',
              border: '1px solid rgba(255,255,255,0.1)',
              display: 'flex',
              flexDirection: 'column',
              gap: 12,
            }}
          >
            <div style={{ fontSize: 16, fontWeight: 600 }}>界面遇到意外错误（已写入崩溃日志）</div>
            <div
              style={{
                fontSize: 12.5,
                color: '#fca5a5',
                background: 'rgba(239,68,68,0.12)',
                padding: '8px 10px',
                borderRadius: 8,
                wordBreak: 'break-word',
              }}
            >
              {this.state.message}
            </div>
            <div style={{ fontSize: 12, color: '#a1a1aa' }}>
              详细堆栈已保存到本地 logs 目录，可打开日志目录打包反馈。
            </div>
            <div style={{ display: 'flex', gap: 8, justifyContent: 'flex-end' }}>
              <button
                type="button"
                className="f-btn"
                onClick={() => sendBridge('openLogsDir')}
              >
                打开日志目录
              </button>
              <button
                type="button"
                className="f-btn primary"
                onClick={() => window.location.reload()}
              >
                重新加载界面
              </button>
            </div>
          </div>
        </div>
      );
    }
    return this.props.children;
  }
}

ReactDOM.createRoot(document.getElementById('root')!).render(
  <React.StrictMode>
    <RootErrorBoundary>
      <App />
    </RootErrorBoundary>
  </React.StrictMode>
);
