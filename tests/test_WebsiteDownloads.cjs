const assert = require('node:assert/strict');
const { readFileSync } = require('node:fs');
const { join } = require('node:path');
const { test } = require('node:test');
const { publishedAurPackages, renderDownloads } = require('../website/render-downloads.cjs');

const page = readFileSync(join(__dirname, '../website/index.html'), 'utf8');
const repo = 'https://github.com/stevenjwheeler/Trophy';
const releaseBase = `${repo}/releases`;
const archName = 'Trophy-1.2.3-x86_64.pkg.tar.zst';
const asset = (name, state = 'uploaded') => ({
  name, state, browser_download_url: `${releaseBase}/download/v1.2.3/${name}`,
});
const release = {
  tag_name: 'v1.2.3',
  html_url: `${releaseBase}/tag/v1.2.3`,
  assets: [
    'Trophy-1.2.3-x86_64.AppImage', 'Trophy-1.2.3-amd64.deb', 'Trophy-1.2.3-x86_64.rpm',
    'Trophy-1.2.3.tar.xz', 'SHA256SUMS',
  ].map(name => asset(name)),
};
const render = (extraAssets = [], aur = []) =>
  renderDownloads(page, { ...release, assets: [...release.assets, ...extraAssets] }, aur);

test('a release without a compatible Arch package preserves the six existing links', () => {
  const rendered = render([
    asset('Trophy-1.2.3-aarch64.pkg.tar.zst'),
    asset('Trophy-1.2.3-debug-x86_64.pkg.tar.zst'),
    asset('Trophy-1.2.2-x86_64.pkg.tar.zst'),
    asset(archName, 'starter'),
  ]);
  assert.match(rendered, /data-release-asset="arch" hidden>/);
  assert.match(rendered, /data-arch-unavailable>/);
  assert.equal(rendered.match(/data-release-asset="[^"]+" href="[^"]+\/download\/v1\.2\.3\//g).length, 6);
  assert.doesNotMatch(rendered, /href="[^"]+\.pkg\.tar\.zst"/);
  assert.doesNotMatch(rendered, /href="https:\/\/aur\.archlinux\.org\/packages\//);
  assert.match(rendered, /data-release-version>v1\.2\.3<\/strong>/);
  assert.match(rendered, /data-release-notes href="[^"]+\/tag\/v1\.2\.3"/);
});

test('an official Arch asset enables the exact download and pacman command', () => {
  const rendered = render([asset(archName)]);
  assert.ok(rendered.includes(`data-release-asset="arch" href="${asset(archName).browser_download_url}"`));
  assert.match(rendered, /data-arch-unavailable hidden>/);
  assert.ok(rendered.includes(`<code data-arch-command>sudo pacman -U ./${archName}</code>`));
});

test('published AUR variants are shown independently of the native download', () => {
  const rendered = render([], ['trophy-recorder']);
  assert.match(rendered, /data-aur-package="trophy-recorder" href="https:\/\/aur\.archlinux\.org\/packages\/trophy-recorder"/);
  assert.match(rendered, /data-aur-pending="trophy-recorder" hidden>/);
  assert.match(rendered, /data-aur-package="trophy-recorder-bin" hidden>/);
  assert.match(rendered, /data-aur-pending="trophy-recorder-bin">/);
  assert.match(rendered, /data-release-asset="arch" hidden>/);
});

test('failure to resolve a required download or an unexpected host fails closed', () => {
  assert.throws(() => renderDownloads(page, { ...release, assets: release.assets.slice(1) }),
    /Latest release is missing appimage/);
  assert.throws(() => render([{ ...asset(archName), browser_download_url: 'https://example.com/fake.pkg.tar.zst' }]),
    /Unexpected GitHub release URL/);
});

test('AUR lookup checks the exact package names and project URL', async () => {
  const published = await publishedAurPackages(async (url, options) => {
    assert.equal(url.origin, 'https://aur.archlinux.org');
    assert.deepEqual(url.searchParams.getAll('arg[]'), ['trophy-recorder-bin', 'trophy-recorder']);
    assert.ok(options.signal instanceof AbortSignal);
    return { ok: true, json: async () => ({
      type: 'multiinfo',
      results: [
        { Name: 'trophy-recorder-bin', URL: `${repo}/` },
        { Name: 'trophy-recorder', URL: 'https://example.com/other-project' },
        { Name: 'trophy', URL: repo },
      ],
    }) };
  });
  assert.deepEqual(published, ['trophy-recorder-bin']);
  await assert.rejects(publishedAurPackages(async () => ({ ok: false, status: 503 })), /HTTP 503/);
});
