// SPDX-License-Identifier: GPL-3.0-or-later
//
// art-imports.mjs - validates the provenance manifest for source code that is
// directly imported from the fixed ART source tree into CaptRAW Core/Libs and
// then substantially adapted/refactored. The manifest is docs/ART-IMPORTS.json
// (metadata only; it never embeds source code).
//
// Schema (schemaVersion 1), UTF-8 JSON:
//
// {
//   "schemaVersion": 1,
//   "upstream": {
//     "project": "ART",
//     "repository": "https://github.com/artraweditor/ART",
//     "commit": "<fixed 40 lowercase hex commit>",
//     "tarballSha256": "<fixed 64 lowercase hex tarball digest>",
//     "license": "GPL-3.0-or-later"
//   },
//   "imports": [
//     {
//       "id": "dcp-metadata",
//       "date": "YYYY-MM-DD",
//       "license": "GPL-3.0-or-later",
//       "upstreamCommit": "<fixed 40 lowercase hex commit>",
//       "localPaths": ["lib/include/captraw/example.hpp", "lib/src/example.cpp"],
//       "upstreamPaths": [
//         { "path": "src/engine/example.cc", "sha256": "<64 lowercase hex>" }
//       ],
//       "adaptation": "Short single-line summary of the rewrite and omissions."
//     }
//   ]
// }
//
// Rules enforced by validateManifest()/auditImports():
// - Unknown fields are rejected at every level; the upstream pin is fixed.
// - Import ids are unique lowercase identifiers; dates are real calendar dates.
// - Paths are normalized relative POSIX paths without "." / ".." / empty
//   segments. localPaths are unique within an import and across the manifest;
//   upstreamPaths are unique within an import.
// - Every local path must exist as a real regular file under the repo root.
// - Local C/C++/Objective-C/TS/JS/Python/Rust/Swift source files must carry a
//   provenance header in their first 16 KiB: an "Adapted from ART" style marker
//   and the fixed upstream commit. Non-source files (docs, data, manifests)
//   only need to exist.
// - With upstreamRoot, every listed upstream file is resolved inside the
//   extracted ART tree without following symlinks/junctions, hashed with
//   streaming SHA-256, and compared to the manifest. All problems are reported.
//
// CLI (read-only, never downloads or unpacks archives):
//   node scripts/art-imports.mjs validate [--manifest <file>] [--root <repo root>] [--upstream-root <extracted ART root>] [--json]
//
// Exit codes: 0 valid, 1 validation/IO failure, 2 usage error.
import {createHash} from 'node:crypto';
import {createReadStream} from 'node:fs';
import {lstat, open, readFile} from 'node:fs/promises';
import {extname, join, resolve} from 'node:path';
import {pathToFileURL} from 'node:url';
import {parseArgs} from 'node:util';

export const SCHEMA_VERSION = 1;
export const UPSTREAM = Object.freeze({
  project: 'ART',
  repository: 'https://github.com/artraweditor/ART',
  commit: '1e0e12c62e4f329d30bb5624d62a23a663ffbe6b',
  tarballSha256: 'cee0ccf71e10e13c195e7ab3fb426564ba051bbaaa39ad43e6ed4d0e997a1855',
  license: 'GPL-3.0-or-later',
});
export const REPO_ROOT = resolve(import.meta.dirname, '..');
export const DEFAULT_MANIFEST_PATH = join(REPO_ROOT, 'docs', 'ART-IMPORTS.json');
export const COMMIT_PATTERN = /^[0-9a-f]{40}$/;
export const SHA256_PATTERN = /^[0-9a-f]{64}$/;
export const HEADER_BYTES = 16 * 1024;
export const PROVENANCE_PHRASES = Object.freeze([
  'Adapted from ART',
  'Derived from ART',
  'Ported from ART',
  'Based on ART',
]);
export const SOURCE_EXTENSIONS = new Set([
  '.c', '.cc', '.cpp', '.cxx', '.h', '.hh', '.hpp', '.hxx', '.inl', '.ipp',
  '.m', '.mm',
  '.ts', '.tsx', '.mts', '.cts', '.js', '.jsx', '.mjs', '.cjs',
  '.py', '.rs', '.swift', '.java', '.kt',
]);

const ID_PATTERN = /^[a-z0-9][a-z0-9._-]*$/;
const LICENSE_PATTERN = /^[A-Za-z0-9.+\-() ]+$/;
const MANIFEST_KEYS = ['schemaVersion', 'upstream', 'imports'];
const UPSTREAM_KEYS = ['project', 'repository', 'commit', 'tarballSha256', 'license'];
const IMPORT_KEYS = ['id', 'date', 'license', 'upstreamCommit', 'localPaths', 'upstreamPaths', 'adaptation'];
const UPSTREAM_PATH_KEYS = ['path', 'sha256'];

const USAGE = [
  'Usage:',
  '  node scripts/art-imports.mjs validate [--manifest <file>] [--root <repo root>] [--upstream-root <extracted ART root>] [--json]',
  '',
  'validate checks docs/ART-IMPORTS.json by default: fixed ART upstream pin, schema and',
  'unknown fields, unique normalized relative paths, local regular files and source',
  'provenance headers. With --upstream-root it also streams SHA-256 of every listed',
  'upstream file and reports mismatches. It is read-only and never downloads archives.',
  '--json prints the full report as JSON (also on validation failure).',
  'Exit codes: 0 valid, 1 validation or IO failure, 2 usage error.',
].join('\n');

const isRecord = value => typeof value === 'object' && value !== null && !Array.isArray(value);

function show(value) {
  try { return JSON.stringify(value) ?? String(value); }
  catch { return String(value); }
}

function fail(source, message) {
  throw new Error(`${source}: ${message}`);
}

function rejectUnknownKeys(value, allowed, field, source) {
  for (const key of Object.keys(value)) {
    if (!allowed.includes(key)) fail(source, `${field ? `${field}.` : ''}${key} is not a supported field`);
  }
}

function requireRelativePath(value, field, source) {
  if (typeof value !== 'string' || value.length === 0) fail(source, `${field} must be a non-empty relative POSIX path`);
  if (/[\u0000-\u001f\u007f]/.test(value)) fail(source, `${field} must not contain control characters`);
  if (value.includes('\\')) fail(source, `${field} "${value}" must use forward slashes ("/") instead of backslashes`);
  if (value.startsWith('/') || /^[A-Za-z]:/.test(value)) fail(source, `${field} "${value}" must be a relative path`);
  if (value.split('/').some(segment => segment === '' || segment === '.' || segment === '..')) {
    fail(source, `${field} "${value}" must not contain empty, "." or ".." path segments`);
  }
  return value;
}

function isValidDate(value) {
  const match = /^(\d{4})-(\d{2})-(\d{2})$/.exec(value);
  if (!match) return false;
  const year = Number(match[1]);
  const month = Number(match[2]);
  const day = Number(match[3]);
  if (month < 1 || month > 12 || day < 1) return false;
  const leap = (year % 4 === 0 && year % 100 !== 0) || year % 400 === 0;
  const days = [31, leap ? 29 : 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31][month - 1];
  return day <= days;
}

// Pure structural validation of the provenance manifest. Does not touch the
// filesystem; see auditImports()/validateImports() for file and hash checks.
export function validateManifest(manifest, source = 'manifest') {
  if (!isRecord(manifest)) fail(source, 'manifest must be a JSON object');
  rejectUnknownKeys(manifest, MANIFEST_KEYS, '', source);
  if (manifest.schemaVersion !== SCHEMA_VERSION) {
    fail(source, `schemaVersion must be ${SCHEMA_VERSION} (got ${show(manifest.schemaVersion)})`);
  }

  const {upstream} = manifest;
  if (!isRecord(upstream)) fail(source, 'upstream must be an object with project, repository, commit, tarballSha256 and license');
  rejectUnknownKeys(upstream, UPSTREAM_KEYS, 'upstream', source);
  const fixedFields = [
    ['project', 'ART project'],
    ['repository', 'ART repository URL'],
    ['commit', 'ART commit'],
    ['tarballSha256', 'ART tarball SHA-256'],
    ['license', 'ART license'],
  ];
  for (const [key, label] of fixedFields) {
    if (upstream[key] !== UPSTREAM[key]) {
      fail(source, `upstream.${key} must be the fixed ${label} "${UPSTREAM[key]}" (got ${show(upstream[key])})`);
    }
  }

  if (!Array.isArray(manifest.imports) || manifest.imports.length === 0) {
    fail(source, 'imports must be a non-empty array');
  }
  const seenIds = new Set();
  const seenLocalPaths = new Map();
  manifest.imports.forEach((entry, index) => {
    const field = `imports[${index}]`;
    if (!isRecord(entry)) fail(source, `${field} must be an object`);
    rejectUnknownKeys(entry, IMPORT_KEYS, field, source);
    if (typeof entry.id !== 'string' || !ID_PATTERN.test(entry.id)) {
      fail(source, `${field}.id must be a lowercase identifier (letters, digits, ".", "_" or "-")`);
    }
    if (seenIds.has(entry.id)) fail(source, `${field}.id duplicates import id "${entry.id}"`);
    seenIds.add(entry.id);
    if (typeof entry.date !== 'string' || !isValidDate(entry.date)) {
      fail(source, `${field}.date must be a real calendar date in YYYY-MM-DD format (got ${show(entry.date)})`);
    }
    if (typeof entry.license !== 'string' || entry.license.length === 0 || entry.license.trim() !== entry.license || !LICENSE_PATTERN.test(entry.license)) {
      fail(source, `${field}.license must be a non-empty SPDX license expression (got ${show(entry.license)})`);
    }
    if (entry.upstreamCommit !== UPSTREAM.commit) {
      fail(source, `${field}.upstreamCommit must be the fixed ART commit "${UPSTREAM.commit}" (got ${show(entry.upstreamCommit)})`);
    }
    if (typeof entry.adaptation !== 'string' || entry.adaptation.trim().length === 0 || /[\u0000-\u001f\u007f]/.test(entry.adaptation)) {
      fail(source, `${field}.adaptation must be a non-empty single-line summary without control characters`);
    }

    if (!Array.isArray(entry.localPaths) || entry.localPaths.length === 0) {
      fail(source, `${field}.localPaths must be a non-empty array`);
    }
    const localInImport = new Set();
    entry.localPaths.forEach((value, pathIndex) => {
      const pathField = `${field}.localPaths[${pathIndex}]`;
      const localPath = requireRelativePath(value, pathField, source);
      if (localInImport.has(localPath)) fail(source, `${pathField} duplicates local path "${localPath}"`);
      localInImport.add(localPath);
      if (seenLocalPaths.has(localPath)) {
        fail(source, `${pathField} local path "${localPath}" is already recorded by import "${seenLocalPaths.get(localPath)}"`);
      }
      seenLocalPaths.set(localPath, entry.id);
    });

    if (!Array.isArray(entry.upstreamPaths) || entry.upstreamPaths.length === 0) {
      fail(source, `${field}.upstreamPaths must be a non-empty array`);
    }
    const upstreamInImport = new Set();
    entry.upstreamPaths.forEach((record, pathIndex) => {
      const pathField = `${field}.upstreamPaths[${pathIndex}]`;
      if (!isRecord(record)) fail(source, `${pathField} must be an object with path and sha256`);
      rejectUnknownKeys(record, UPSTREAM_PATH_KEYS, pathField, source);
      const upstreamPath = requireRelativePath(record.path, `${pathField}.path`, source);
      if (upstreamInImport.has(upstreamPath)) fail(source, `${pathField}.path duplicates upstream path "${upstreamPath}"`);
      upstreamInImport.add(upstreamPath);
      if (typeof record.sha256 !== 'string' || !SHA256_PATTERN.test(record.sha256)) {
        fail(source, `${pathField}.sha256 must be a 64-character lowercase hexadecimal SHA-256 digest`);
      }
    });
  });
  return manifest;
}

function isSourcePath(path) {
  return SOURCE_EXTENSIONS.has(extname(path).toLowerCase());
}

async function readHeader(file) {
  const handle = await open(file, 'r');
  try {
    const buffer = Buffer.alloc(HEADER_BYTES);
    const {bytesRead} = await handle.read(buffer, 0, HEADER_BYTES, 0);
    return buffer.subarray(0, bytesRead).toString('utf8');
  } finally {
    await handle.close();
  }
}

async function sha256File(file) {
  const hash = createHash('sha256');
  for await (const chunk of createReadStream(file)) hash.update(chunk);
  return hash.digest('hex');
}

// Returns the first symlinked relative path prefix under root, or null when
// no existing component is a link. Used to refuse local paths through links.
async function findSymlinkComponent(root, relativePath) {
  const segments = relativePath.split('/');
  let current = root;
  for (let index = 0; index < segments.length; index++) {
    current = join(current, segments[index]);
    let info;
    try { info = await lstat(current); }
    catch { return null; }
    if (info.isSymbolicLink()) return segments.slice(0, index + 1).join('/');
    if (index < segments.length - 1 && !info.isDirectory()) return null;
  }
  return null;
}

// Returns null when dir is a real directory, otherwise an error suffix.
async function inspectDirectory(dir) {
  let info;
  try { info = await lstat(dir); }
  catch (error) {
    if (error.code === 'ENOENT' || error.code === 'ENOTDIR') return `directory does not exist: ${dir}`;
    return `cannot inspect directory ${dir}: ${error.message}`;
  }
  if (info.isSymbolicLink()) return `path must be a real directory, not a symbolic link: ${dir}`;
  if (!info.isDirectory()) return `path is not a directory: ${dir}`;
  return null;
}

// Walks a manifest-relative upstream path inside root without following any
// symlink component. Returns {file} for a regular file or {error} otherwise.
async function inspectUpstreamFile(root, relativePath) {
  const segments = relativePath.split('/');
  let current = root;
  for (let index = 0; index < segments.length; index++) {
    current = join(current, segments[index]);
    let info;
    try { info = await lstat(current); }
    catch (error) {
      if (error.code === 'ENOENT' || error.code === 'ENOTDIR') {
        return {error: `file does not exist under ${root}: "${relativePath}"`};
      }
      return {error: `cannot inspect path under ${root}: "${relativePath}" (${error.message})`};
    }
    const partial = segments.slice(0, index + 1).join('/');
    if (info.isSymbolicLink()) {
      return {error: `path contains a symbolic link (not allowed) at "${partial}" under ${root}`};
    }
    if (index < segments.length - 1) {
      if (!info.isDirectory()) {
        return {error: `file does not exist under ${root}: "${relativePath}" ("${partial}" is not a directory)`};
      }
      continue;
    }
    if (!info.isFile()) {
      return {error: `path is not a regular file: "${relativePath}" under ${root}`};
    }
    return {file: current};
  }
  return {error: `invalid upstream path: "${relativePath}"`};
}

// Reads the manifest and checks everything that can be checked without the
// archive. Collects all problems in report.errors instead of throwing.
export async function auditImports({manifestPath = DEFAULT_MANIFEST_PATH, root = REPO_ROOT, upstreamRoot} = {}) {
  if (typeof manifestPath !== 'string' || manifestPath.length === 0) throw new Error('manifest path must be a non-empty file path');
  if (typeof root !== 'string' || root.length === 0) throw new Error('root path must be a non-empty directory path');
  if (upstreamRoot !== undefined && (typeof upstreamRoot !== 'string' || upstreamRoot.length === 0)) {
    throw new Error('upstream root must be a non-empty directory path');
  }
  const manifestFile = resolve(manifestPath);
  const rootDir = resolve(root);
  const upstreamDir = upstreamRoot === undefined ? null : resolve(upstreamRoot);
  const report = {
    ok: false,
    manifest: manifestFile,
    root: rootDir,
    upstreamRoot: upstreamDir,
    schemaVersion: null,
    imports: 0,
    localFiles: 0,
    upstreamFiles: 0,
    upstreamChecked: false,
    errors: [],
  };

  let raw;
  try { raw = await readFile(manifestFile, 'utf8'); }
  catch (error) {
    report.errors.push(error.code === 'ENOENT' || error.code === 'ENOTDIR'
      ? `manifest file does not exist: ${manifestFile}`
      : `cannot read manifest ${manifestFile}: ${error.message}`);
    return report;
  }
  let manifest;
  try { manifest = JSON.parse(raw); }
  catch (error) {
    report.errors.push(`manifest ${manifestFile} is not valid JSON: ${error.message}`);
    return report;
  }
  try { validateManifest(manifest, manifestFile); }
  catch (error) {
    report.errors.push(error.message);
    return report;
  }

  report.schemaVersion = manifest.schemaVersion;
  report.imports = manifest.imports.length;
  report.localFiles = manifest.imports.reduce((sum, entry) => sum + entry.localPaths.length, 0);
  report.upstreamFiles = manifest.imports.reduce((sum, entry) => sum + entry.upstreamPaths.length, 0);

  const rootError = await inspectDirectory(rootDir);
  if (rootError) report.errors.push(`repo root ${rootError}`);
  else {
    for (const entry of manifest.imports) {
      for (const localPath of entry.localPaths) {
        const absolute = join(rootDir, ...localPath.split('/'));
        const symlinkedComponent = await findSymlinkComponent(rootDir, localPath);
        if (symlinkedComponent !== null) {
          report.errors.push(`import "${entry.id}" local path contains a symbolic link (not allowed) at "${symlinkedComponent}" under ${rootDir}`);
          continue;
        }
        let info;
        try { info = await lstat(absolute); }
        catch (error) {
          if (error.code === 'ENOENT' || error.code === 'ENOTDIR') {
            report.errors.push(`import "${entry.id}" local file does not exist: ${localPath} (under ${rootDir})`);
          } else {
            report.errors.push(`import "${entry.id}" cannot inspect local file "${localPath}": ${error.message}`);
          }
          continue;
        }
        if (info.isSymbolicLink()) {
          report.errors.push(`import "${entry.id}" local path must be a regular file, not a symbolic link: ${localPath}`);
          continue;
        }
        if (!info.isFile()) {
          report.errors.push(`import "${entry.id}" local path is not a regular file: ${localPath}`);
          continue;
        }
        if (!isSourcePath(localPath)) continue;
        let header;
        try { header = await readHeader(absolute); }
        catch (error) {
          report.errors.push(`import "${entry.id}" cannot read local source file "${localPath}": ${error.message}`);
          continue;
        }
        const missing = [];
        if (!PROVENANCE_PHRASES.some(phrase => header.includes(phrase))) missing.push('an "Adapted from ART" provenance marker');
        if (!header.includes(manifest.upstream.commit)) missing.push(`the fixed ART commit ${manifest.upstream.commit}`);
        if (missing.length) {
          report.errors.push(`import "${entry.id}" local source file header is missing ${missing.join(' and ')}: ${localPath}`);
        }
      }
    }
  }

  if (upstreamDir !== null) {
    const upstreamError = await inspectDirectory(upstreamDir);
    if (upstreamError) report.errors.push(`upstream root ${upstreamError}`);
    else {
      report.upstreamChecked = true;
      for (const entry of manifest.imports) {
        for (const record of entry.upstreamPaths) {
          const inspection = await inspectUpstreamFile(upstreamDir, record.path);
          if (inspection.error) {
            report.errors.push(`import "${entry.id}" upstream ${inspection.error}`);
            continue;
          }
          let actual;
          try { actual = await sha256File(inspection.file); }
          catch (error) {
            report.errors.push(`import "${entry.id}" cannot read upstream file "${record.path}": ${error.message}`);
            continue;
          }
          if (actual !== record.sha256) {
            report.errors.push(`import "${entry.id}" upstream file "${record.path}" SHA-256 mismatch: manifest records ${record.sha256}, actual is ${actual}`);
          }
        }
      }
    }
  }

  report.ok = report.errors.length === 0;
  return report;
}

// Same as auditImports(), but throws one Error (with .report) when invalid.
export async function validateImports(options) {
  const report = await auditImports(options);
  if (!report.ok) {
    const error = new Error(report.errors.join('\n'));
    error.report = report;
    throw error;
  }
  return report;
}

function formatHuman(report) {
  if (!report.ok) {
    return report.errors.map(message => `art-imports: ${message}`).join('\n');
  }
  const lines = [
    `art-imports: manifest valid: ${report.manifest}`,
    `art-imports: imports=${report.imports} localFiles=${report.localFiles} upstreamFiles=${report.upstreamFiles}`,
  ];
  lines.push(report.upstreamChecked
    ? `art-imports: upstream hashes verified (${report.upstreamFiles} files) under ${report.upstreamRoot}`
    : 'art-imports: upstream hashes not checked (pass --upstream-root to verify)');
  return lines.join('\n');
}

async function main(argv) {
  let values, positionals;
  try {
    ({values, positionals} = parseArgs({
      args: argv,
      options: {
        manifest: {type: 'string'},
        root: {type: 'string'},
        'upstream-root': {type: 'string'},
        json: {type: 'boolean'},
        help: {type: 'boolean', short: 'h'},
      },
      allowPositionals: true,
    }));
  } catch (error) {
    console.error(`art-imports: ${error.message}\n${USAGE}`);
    return 2;
  }
  if (values.help) { console.log(USAGE); return 0; }
  if (positionals.length !== 1 || positionals[0] !== 'validate') {
    console.error(`art-imports: expected exactly one command: validate\n${USAGE}`);
    return 2;
  }

  let report;
  try {
    report = await auditImports({
      manifestPath: values.manifest ?? DEFAULT_MANIFEST_PATH,
      root: values.root ?? REPO_ROOT,
      upstreamRoot: values['upstream-root'],
    });
  } catch (error) {
    console.error(`art-imports: ${error instanceof Error ? error.message : String(error)}`);
    return 1;
  }
  if (values.json) console.log(JSON.stringify(report, null, 2));
  else if (report.ok) console.log(formatHuman(report));
  else console.error(formatHuman(report));
  return report.ok ? 0 : 1;
}

if (process.argv[1] && import.meta.url === pathToFileURL(resolve(process.argv[1])).href) {
  process.exitCode = await main(process.argv.slice(2));
}
