const REPO = 'stevenjwheeler/Trophy';
const AUR_PACKAGES = ['trophy-recorder-bin', 'trophy-recorder'];
const REQUIRED_ASSETS = {
  appimage: /^Trophy-.*-x86_64\.AppImage$/,
  deb: /^Trophy-.*-amd64\.deb$/,
  rpm: /^Trophy-.*-x86_64\.rpm$/,
  archive: /^Trophy-.*\.tar\.xz$/,
  checksums: /^SHA256SUMS$/,
};

const escapeHtml = value => value.replaceAll('&', '&amp;').replaceAll('<', '&lt;')
  .replaceAll('>', '&gt;').replaceAll('"', '&quot;').replaceAll("'", '&#39;');

function githubUrl(value) {
  const url = new URL(value);
  if (url.protocol !== 'https:' || url.hostname !== 'github.com' ||
      !url.pathname.startsWith(`/${REPO}/releases/`)) {
    throw new Error(`Unexpected GitHub release URL: ${value}`);
  }
  return escapeHtml(url.href);
}

function renderDownloads(page, release, publishedAur = []) {
  const downloads = {};
  for (const [key, pattern] of Object.entries(REQUIRED_ASSETS)) {
    const asset = release.assets.find(a => a.state === 'uploaded' && pattern.test(a.name));
    if (!asset) throw new Error(`Latest release is missing ${key}; keeping the previous site deployment.`);
    downloads[key] = githubUrl(asset.browser_download_url);
  }

  const tag = /^v?(\d+\.\d+\.\d+)$/.exec(release.tag_name);
  const archName = tag && `Trophy-${tag[1]}-x86_64.pkg.tar.zst`;
  const arch = release.assets.find(a => a.state === 'uploaded' && a.name === archName);
  let updated = 0;
  let rendered = page.replace(/<a\b[^>]*\bdata-release-asset="([^"]+)"[^>]*>/g, (element, key) => {
    if (key === 'arch') {
      return arch ? element.replace(' hidden>', ` href="${githubUrl(arch.browser_download_url)}">`) : element;
    }
    if (!Object.hasOwn(downloads, key)) throw new Error(`Unknown download key: ${key}`);
    updated++;
    return element.replace(/href="[^"]*"/, `href="${downloads[key]}"`);
  });
  if (updated !== 6) throw new Error(`Expected six existing download links, found ${updated}`);
  if (arch) {
    rendered = rendered
      .replace(' data-arch-unavailable>', ' data-arch-unavailable hidden>')
      .replace(/(<code data-arch-command>)[^<]+(<\/code>)/, `$1sudo pacman -U ./${archName}$2`);
  }
  for (const name of AUR_PACKAGES) {
    if (!publishedAur.includes(name)) continue;
    rendered = rendered
      .replace(`data-aur-package="${name}" hidden>`,
        `data-aur-package="${name}" href="https://aur.archlinux.org/packages/${name}">`)
      .replace(`data-aur-pending="${name}">`, `data-aur-pending="${name}" hidden>`);
  }

  let versions = 0;
  rendered = rendered.replace(/(<strong\b[^>]*\bdata-release-version\b[^>]*>)[^<]*(<\/strong>)/g,
    (_, start, end) => {
      versions++;
      return start + escapeHtml(release.tag_name) + end;
    });
  let notesLinks = 0;
  rendered = rendered.replace(/<a\b[^>]*\bdata-release-notes\b[^>]*>/g, element => {
    notesLinks++;
    return element.replace(/href="[^"]*"/, `href="${githubUrl(release.html_url)}"`);
  });
  if (versions !== 1 || notesLinks !== 1) throw new Error('Expected one release version and one release-notes link');
  return rendered;
}

async function publishedAurPackages(fetcher = fetch) {
  const url = new URL('https://aur.archlinux.org/rpc/v5/info');
  for (const name of AUR_PACKAGES) url.searchParams.append('arg[]', name);
  const response = await fetcher(url, { redirect: 'error', signal: AbortSignal.timeout(5000) });
  if (!response.ok) throw new Error(`AUR lookup returned HTTP ${response.status}`);
  const data = await response.json();
  if (data.type !== 'multiinfo' || !Array.isArray(data.results)) throw new Error('Invalid AUR info response');
  return AUR_PACKAGES.filter(name => data.results.some(pkg =>
    pkg.Name === name && pkg.URL?.replace(/\/$/, '') === `https://github.com/${REPO}`));
}

module.exports = { publishedAurPackages, renderDownloads };
