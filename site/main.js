(() => {
  'use strict';

  const root = document.documentElement;
  const themeButton = document.getElementById('theme-toggle');
  const themeOrder = ['auto', 'light', 'dark'];
  const t = (key, fallback) => (window.CPYOS_I18N ? window.CPYOS_I18N.t(key, fallback) : fallback);
  const themeLabel = () => ({
    auto: t('ui.theme.auto', '自动'),
    light: t('ui.theme.light', '浅色'),
    dark: t('ui.theme.dark', '深色'),
  });

  function currentTheme() {
    const saved = root.dataset.theme;
    return saved === 'light' || saved === 'dark' ? saved : 'auto';
  }

  function applyTheme(theme) {
    if (theme === 'auto') {
      delete root.dataset.theme;
      try { localStorage.removeItem('cpyos-theme'); } catch (error) {}
    } else {
      root.dataset.theme = theme;
      try { localStorage.setItem('cpyos-theme', theme); } catch (error) {}
    }
    if (themeButton) {
      const label = `${themeLabel()[theme]}`;
      themeButton.title = t('ui.theme.aria', '主题：{label}（点击切换）').replace('{label}', label);
      themeButton.setAttribute('aria-label', themeButton.title);
    }
  }

  if (themeButton) {
    applyTheme(currentTheme());
    themeButton.addEventListener('click', () => {
      const next = themeOrder[(themeOrder.indexOf(currentTheme()) + 1) % themeOrder.length];
      applyTheme(next);
    });
  }

  // site/flash/page.js marks the page ready. If the module never loads (blocked
  // file, syntax error) the connect button would stay inert; say so instead.
  window.addEventListener('load', () => {
    setTimeout(() => {
      if (document.documentElement.dataset.flasher === 'ready') return;
      const hint = document.getElementById('flash-browser-hint');
      if (hint) {
        hint.hidden = false;
        hint.textContent = t('main.flashLoadFail', '刷机组件未能加载。请刷新页面，或下载完整安装包按文档手动刷写。');
      }
      const button = document.getElementById('flash-connect');
      if (button) button.disabled = true;
    }, 2000);
  });

  // Device picker: the flasher re-checks the chip after connecting, but the card
  // must reflect the click (and the chosen board is remembered). The installer
  // dispatches one change event when detection shows the other device.
  function selectDeviceCard(value) {
    document.querySelectorAll('.device-card').forEach((card) => {
      const input = card.querySelector('input[type="radio"]');
      card.classList.toggle('selected', input && input.value === value);
    });
  }

  const deviceInputs = document.querySelectorAll('input[name="flash-device"]');
  deviceInputs.forEach((input) => {
    input.addEventListener('change', () => {
      if (!input.checked) return;
      selectDeviceCard(input.value);
      try { localStorage.setItem('cpyos-flash-device', input.value); } catch (error) {}
    });
  });

  {
    let savedDevice = 'pico';
    try { savedDevice = localStorage.getItem('cpyos-flash-device') || 'pico'; } catch (error) {}
    const saved = document.querySelector(`input[name="flash-device"][value="${savedDevice}"]`);
    if (saved) {
      saved.checked = true;
      selectDeviceCard(savedDevice);
    }
  }

  function el(id) { return document.getElementById(id); }

  function setLink(id, href) {
    const node = el(id);
    if (node && href) node.href = href;
  }

  function formatDate(value) {
    if (!value) return 'READ PICO + E-INK4 PLUS';
    const date = new Date(value);
    if (Number.isNaN(date.getTime())) return 'READ PICO';
    return `READ PICO + E-INK4 PLUS · ${date.getUTCFullYear()}.${String(date.getUTCMonth() + 1).padStart(2, '0')}.${String(date.getUTCDate()).padStart(2, '0')}`;
  }

  let latestRelease = null;

  function renderNotes() {
    const notesNode = el('release-notes');
    if (!notesNode || !latestRelease) return;
    const lang = window.CPYOS_I18N ? window.CPYOS_I18N.lang : 'zh';
    const notes = latestRelease.notes?.[lang] || latestRelease.notes?.zh || [];
    if (!Array.isArray(notes) || !notes.length) return;
    notesNode.replaceChildren(...notes.map((note) => {
      const li = document.createElement('li');
      li.textContent = note;
      return li;
    }));
  }

  async function loadRelease() {
    let latest;
    try {
      const response = await fetch('./latest.json', { cache: 'no-cache' });
      if (!response.ok) throw new Error(`HTTP ${response.status}`);
      latest = await response.json();
    } catch (error) {
      // A checkout without a release still renders the fallback version and
      // points the download links at the releases page.
      return;
    }

    const version = latest.version;
    if (!version) return;

    for (const id of ['release-version', 'hero-version', 'spec-version']) {
      const node = el(id);
      if (node) node.textContent = version;
    }
    const dateNode = el('release-date');
    if (dateNode) dateNode.textContent = formatDate(latest.publishedAt);

    latestRelease = latest;
    renderNotes();

    const base = `./downloads/${version}`;
    const sha = latest.firmware && latest.firmware.sha256 ? latest.firmware.sha256 : '';
    const shaNode = el('firmware-sha');
    if (shaNode) shaNode.textContent = sha || '—';

    const copy = el('copy-sha');
    if (copy && sha) {
      copy.addEventListener('click', async () => {
        try {
          await navigator.clipboard.writeText(sha);
          copy.textContent = t('install.copied', '已复制');
          setTimeout(() => { copy.textContent = t('install.copy', '复制'); }, 1600);
        } catch (error) {
          copy.textContent = t('install.copyFail', '复制失败');
        }
      });
    }

    // The flasher reads downloads/<version>/install-plan-<device>.json itself;
    // this page only owns the download links and the release notes.
    const releaseUrl = `https://github.com/Yana-Hangabina/cpyos/releases/tag/cpyos-${encodeURIComponent(version)}`;
    const zipUrl = `https://github.com/Yana-Hangabina/cpyos/releases/download/cpyos-${encodeURIComponent(version)}/cpyos-readpico-${encodeURIComponent(version)}-full.zip`;
    const plusSelected = document.querySelector('input[name="flash-device"]:checked')?.value === 'plus';
    if (!plusSelected) setLink('download-app', `${base}/readpico-firmware.bin`);
    setLink('download-sums', `${base}/SHA256SUMS`);
    setLink('download-zip', zipUrl);
    setLink('download-release', releaseUrl);
  }

  const reveal = document.querySelectorAll('.reveal');
  if ('IntersectionObserver' in window && !window.matchMedia('(prefers-reduced-motion: reduce)').matches) {
    const observer = new IntersectionObserver((entries) => {
      for (const entry of entries) {
        if (entry.isIntersecting) {
          entry.target.classList.add('on');
          observer.unobserve(entry.target);
        }
      }
    }, { rootMargin: '0px 0px -8% 0px', threshold: 0.08 });
    reveal.forEach((node) => observer.observe(node));
  } else {
    reveal.forEach((node) => node.classList.add('on'));
  }

  window.addEventListener('cpyos:langchange', () => {
    applyTheme(currentTheme());
    renderNotes();
    const copy = el('copy-sha');
    if (copy && !copy.disabled) copy.textContent = t('install.copy', '复制');
  });

  loadRelease();
})();
