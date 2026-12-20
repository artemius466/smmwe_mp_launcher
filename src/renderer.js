const title = document.querySelector('#status-title');
const detail = document.querySelector('#status-detail');
const progress = document.querySelector('#progress');
const form = document.querySelector('#launch-form');
const channel = document.querySelector('#channel');
const launch = document.querySelector('#launch');

if (new URLSearchParams(location.search).get('channel') === 'early-access') {
    channel.value = 'early-access';
}

window.launcher.onStatus(state => {
    title.textContent = state.title;
    detail.textContent = state.detail;
    progress.hidden = Boolean(state.error);
    form.hidden = !state.error;
    if (state.error) launch.textContent = 'Try again';

    if (typeof state.progress === 'number') {
        progress.value = state.progress;
    } else {
        progress.removeAttribute('value');
    }
});

document.querySelector('#close').addEventListener('click', () => window.launcher.close());
form.addEventListener('submit', event => {
    event.preventDefault();
    form.hidden = true;
    window.launcher.launch(channel.value);
});
