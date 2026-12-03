const title = document.querySelector('#status-title');
const detail = document.querySelector('#status-detail');
const progress = document.querySelector('#progress');
const retry = document.querySelector('#retry');

window.launcher.onStatus(state => {
    title.textContent = state.title;
    detail.textContent = state.detail;
    progress.hidden = Boolean(state.error);
    retry.hidden = !state.error;

    if (typeof state.progress === 'number') {
        progress.value = state.progress;
    } else {
        progress.removeAttribute('value');
    }
});

document.querySelector('#close').addEventListener('click', () => window.launcher.close());
retry.addEventListener('click', () => window.launcher.retry());

const firstPaint = new PerformanceObserver(entries => {
    if (!entries.getEntriesByName('first-contentful-paint').length) return;
    firstPaint.disconnect();
    window.launcher.painted();
});
firstPaint.observe({ type: 'paint', buffered: true });
