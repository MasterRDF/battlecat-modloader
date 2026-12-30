// Mod lists for the mod loader (version.dll), served by a BattleCat server at /modloader/.
//
// What a server says about mods is its mode, server.ini [Mods] ModsMode (or the environment variable XD_MODS_MODE;
// not "Mode", which BattleCat's own settings reader would take for [Server] Mode):
//
//   Vanilla  No mod list: players who join get the plain game, whatever mods they have installed.
//   Modded   The published mod list: PublishFolder (XD_MODS_PUBLISH) holds index.txt, objects/<sha256> and the
//            seed archives that publish_mods.py writes, and every file there is served as it is. Players download
//            the listed mods and only those are on.
//   Local    This PC's own local server: the list is made from ModsFolder (XD_MODS_DIR), the game's mods folder,
//            and its local_list.txt ("on <folder>" / "off <folder>"; a mod folder it does not name yet is added as
//            on). The loader takes a local list only from a server on its own PC, and turns on the folders it names
//            as they are, without downloading or changing anything.
//
// Without a ModsMode: Local when ModsFolder is set, else Vanilla.
//
// Use: import { createModloader } from "./modloader_route.js"; const modloader = createModloader();
// then first thing in the request handler, once the URL is parsed: if (modloader.handle(request, response, url)) return;
import fs from "node:fs";
import path from "node:path";
import { fileURLToPath } from "node:url";

const HERE = path.dirname(fileURLToPath(import.meta.url));
export const LIST_FILE = "local_list.txt";
const LIST_HEAD = [
  "# The mods of your local server, one line each: \"on <mod folder>\" or \"off <mod folder>\".",
  "# Only the mods that are on are loaded when you play on your local server, in the game and in the server's data.",
  "# A mod you install later is added here as on. The mod loader's Mods window edits this file; you can too.",
];

// [Mods] of server.ini, read here so that the module needs nothing from the server's own configuration code.
function iniMods(file) {
  const out = {};
  let text;
  try { text = fs.readFileSync(file, "utf8"); } catch { return out; }
  let section = "";
  for (const raw of text.split(/\r?\n/u)) {
    const line = raw.trim();
    if (!line || line.startsWith(";") || line.startsWith("#")) continue;
    const header = /^\[(.+)\]$/u.exec(line);
    if (header) { section = header[1].trim().toLowerCase(); continue; }
    const pair = /^([^=]+)=(.*)$/u.exec(line);
    if (pair && section === "mods") out[pair[1].trim().toLowerCase()] = pair[2].trim();
  }
  return out;
}

export function settings({ iniFile = path.join(HERE, "..", "..", "server.ini"), environment = process.env } = {}) {
  const ini = iniMods(iniFile);
  const modsFolder = String(environment.XD_MODS_DIR ?? ini.modsfolder ?? "").trim();
  const publishFolder = String(environment.XD_MODS_PUBLISH ?? ini.publishfolder ?? "").trim();
  let mode = String(environment.XD_MODS_MODE ?? ini.modsmode ?? "").trim().toLowerCase();
  if (!mode) mode = modsFolder ? "local" : "vanilla";
  if (!["vanilla", "modded", "local"].includes(mode)) throw new Error(`[Mods] ModsMode must be Vanilla, Modded or Local, not '${mode}'`);
  if (mode === "local" && !modsFolder) throw new Error("[Mods] ModsMode=Local needs ModsFolder (the game's mods folder)");
  if (mode === "modded" && !publishFolder) throw new Error("[Mods] ModsMode=Modded needs PublishFolder (what publish_mods.py writes)");
  return { mode, modsFolder, publishFolder };
}

// The mod folders of a mods folder: folders (not the loader's own, which start with a dot) that hold a mod's
// game files (data, add), server files (server) or a blocklist.txt (a mod that only hides game files, such as a
// lock on the game's own guns).
export function modFolders(modsFolder) {
  let entries = [];
  try { entries = fs.readdirSync(modsFolder, { withFileTypes: true }); } catch { return []; }
  return entries.filter(entry => entry.isDirectory() && !entry.name.startsWith(".") &&
    ["data", "add", "server", "blocklist.txt"].some(part => fs.existsSync(path.join(modsFolder, entry.name, part))))
    .map(entry => entry.name).sort((a, b) => (a < b ? -1 : a > b ? 1 : 0));
}

// The local list as { folder: on }, every mod folder in it: the file's say, and a mod it does not name yet as on.
// The file is written back when that adds or drops a line, so that it always lists the mods there are.
export function localList(modsFolder) {
  const file = path.join(modsFolder, LIST_FILE);
  const said = new Map();
  let text = "";
  try { text = fs.readFileSync(file, "utf8"); } catch { /* no list yet: every mod is on */ }
  for (const raw of text.split(/\r?\n/u)) {
    const match = /^\s*(on|off)\s+(.+?)\s*$/iu.exec(raw);
    if (match) said.set(match[2].toLowerCase(), match[1].toLowerCase() === "on");
  }
  const folders = modFolders(modsFolder);
  const list = Object.fromEntries(folders.map(name => [name, said.get(name.toLowerCase()) ?? true]));
  const lines = [...LIST_HEAD, ...folders.map(name => `${list[name] ? "on" : "off"} ${name}`)];
  const wanted = lines.join("\r\n") + "\r\n";
  if (wanted !== text) {
    try { fs.writeFileSync(file, wanted, "utf8"); } catch { /* a read-only folder: the list still holds */ }
  }
  return list;
}

// What the loader reads from a local server.
export function localIndex(modsFolder) {
  const list = localList(modsFolder);
  const on = Object.keys(list).filter(name => list[name]);
  return ["local 1", `# ${on.length} of ${Object.keys(list).length} mods of ${modsFolder} are on (${LIST_FILE})`,
    ...on.map(name => `m ${name}`)].join("\n") + "\n";
}

// A path below /modloader/ that may be served from the published folder: one or two plain names (objects/<sha>).
function publishedPath(relative) {
  const parts = relative.split("/");
  if (parts.length < 1 || parts.length > 2) return null;
  if (parts.some(part => !part || part.startsWith(".") || /[\\:*?"<>|\0]/u.test(part))) return null;
  return parts;
}

function send(response, status, body, type = "text/plain; charset=utf-8") {
  const payload = Buffer.from(body, "utf8");
  response.writeHead(status, { "content-type": type, "content-length": payload.length, "cache-control": "no-store" });
  response.end(payload);
}

export function createModloader(options = {}) {
  const config = settings(options);
  const logger = options.logger;
  logger?.info?.("modloader.mode", { mode: config.mode, modsFolder: config.modsFolder, publishFolder: config.publishFolder });
  return {
    config,
    // Answers a request below /modloader/; false for any other request (the server goes on as before).
    handle(request, response, url) {
      if (!url.pathname.startsWith("/modloader/")) return false;
      const method = (request.method ?? "GET").toUpperCase();
      if (method !== "GET" && method !== "HEAD") { send(response, 405, "method not allowed\n"); return true; }
      let relative;
      try { relative = decodeURIComponent(url.pathname.slice("/modloader/".length)); } catch { send(response, 400, "bad path\n"); return true; }
      if (config.mode === "vanilla") { send(response, 404, "this server has no mods\n"); return true; }
      if (config.mode === "local") {
        if (relative !== "index.txt") { send(response, 404, "not found\n"); return true; }
        send(response, 200, localIndex(config.modsFolder));
        return true;
      }
      const parts = publishedPath(relative);
      if (!parts) { send(response, 400, "bad path\n"); return true; }
      const file = path.join(config.publishFolder, ...parts);
      let stat;
      try { stat = fs.statSync(file); } catch { stat = null; }
      if (!stat?.isFile()) { send(response, 404, "not found\n"); return true; }
      response.writeHead(200, { "content-type": "application/octet-stream", "content-length": stat.size,
        "cache-control": relative === "index.txt" ? "no-store" : "public, max-age=86400" });
      if (method === "HEAD") { response.end(); return true; }
      const stream = fs.createReadStream(file);
      stream.on("error", () => { if (!response.destroyed) response.destroy(); });
      stream.pipe(response);
      return true;
    },
  };
}
