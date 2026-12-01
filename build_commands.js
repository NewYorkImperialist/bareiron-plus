// Generates src/command_data.c and include/command_data.h:
//  - the Declare Commands trees (one for logged-in owners, one for owners
//    before "!op", one for everyone else), so the client autocompletes and
//    highlights /commands itself;
//  - a 4-byte FNV-1a fingerprint of every item name, so /give can take a
//    name: the client already knows the names, the server only needs to
//    turn one back into an ID.
// Everything is const, so on the ESP32 it lives in flash, not RAM.
//
//   node build_commands.js
//
// Inputs: notchian/generated/reports/registries.json (argument parser IDs,
// item IDs). Output is deterministic; rerun it after a version update.

const fs = require("fs");
const path = require("path");

const registries = JSON.parse(fs.readFileSync(path.join(__dirname, "notchian/generated/reports/registries.json"), "utf8"));

const parserIds = registries["minecraft:command_argument_type"].entries;
function parser (name) {
  if (!(name in parserIds)) throw new Error(`Unknown argument parser "${name}"`);
  return parserIds[name].protocol_id;
}

function varInt (value) {
  const out = [];
  value >>>= 0;
  while (value & ~0x7F) { out.push((value & 0x7F) | 0x80); value >>>= 7; }
  out.push(value);
  return out;
}
function string (s) {
  const bytes = Buffer.from(s, "utf8");
  return [...varInt(bytes.length), ...bytes];
}
function int32 (v) {
  const b = Buffer.alloc(4);
  b.writeInt32BE(v);
  return [...b];
}

// Tree nodes
const literal = (name, executable, children = []) => ({ type: 1, name, executable, children });
// A literal that redirects to another root command, like vanilla's
// /tell and /w (MsgCommand: literal("tell").redirect(msg))
const alias = (name, target) => ({ type: 1, name, executable: false, children: [], redirect: target });
const argument = (name, parserName, properties, executable, children = []) =>
  ({ type: 2, name, parser: parser(parserName), properties, executable, children });

// Parser properties (wiki.vg / vanilla ArgumentTypeInfos)
const integer = (min, max) => {
  let flags = 0; const rest = [];
  if (min !== undefined) { flags |= 1; rest.push(...int32(min)); }
  if (max !== undefined) { flags |= 2; rest.push(...int32(max)); }
  return [flags, ...rest];
};
const GREEDY_STRING = varInt(2);   // brigadier:string, greedy phrase
const ONE_PLAYER = [0x01 | 0x02];  // minecraft:entity: single, players only
const PLAYERS = [0x02];            // minecraft:entity: players only (@a ok)
// minecraft:resource_key with a registry: the client suggests its names
const resourceKey = registry => string(registry);

// Serializes a tree as the Declare Commands payload (after the packet ID):
// node count, nodes (root first), root index
function serializeTree (rootChildren) {
  const nodes = [];
  const add = node => {
    const index = nodes.length;
    nodes.push(node);
    node.childIndices = (node.children || []).map(add);
    return index;
  };
  add({ type: 0, children: rootChildren });
  const rootIndex = name => {
    const i = nodes.findIndex(n => n.type === 1 && n.name === name && rootChildren.includes(n));
    if (i < 0) throw new Error(`Redirect to unknown command "${name}"`);
    return i;
  };

  const out = [...varInt(nodes.length)];
  for (const node of nodes) {
    out.push(node.type | (node.executable ? 0x04 : 0) | (node.redirect ? 0x08 : 0));
    out.push(...varInt(node.childIndices.length));
    for (const child of node.childIndices) out.push(...varInt(child));
    if (node.redirect) out.push(...varInt(rootIndex(node.redirect)));
    if (node.type !== 0) out.push(...string(node.name));
    if (node.type === 2) out.push(...varInt(node.parser), ...node.properties);
  }
  out.push(...varInt(0));
  return out;
}

// What everyone else sees: only vanilla commands a non-op player has (and
// this server implements), named as vanilla names them, so the server looks
// vanilla to them
const vanilla = [
  literal("help", true, [
    argument("command", "brigadier:string", GREEDY_STRING, true)
  ]),
  literal("msg", false, [
    argument("targets", "minecraft:entity", PLAYERS, false, [
      argument("message", "brigadier:string", GREEDY_STRING, true)
    ])
  ]),
  alias("tell", "msg"),
  alias("w", "msg")
];

// Owners' commands before "!op" (the same ones work typed with "!")
const everyone = [
  literal("help", true),
  literal("spawn", true),
  literal("reload", true),
  literal("msg", false, [
    argument("player", "minecraft:entity", ONE_PLAYER, false, [
      argument("message", "brigadier:string", GREEDY_STRING, true)
    ])
  ]),
  alias("tell", "msg"),
  alias("w", "msg")
];

// Owners get these too (OWNER_NAMES, verified by Velocity or !op)
const owner = [
  ...everyone,
  // Vanilla's form: /give <targets> <item> [count]
  literal("give", false, [
    argument("targets", "minecraft:entity", PLAYERS, false, [
      argument("item", "minecraft:item_stack", [], true, [
        argument("count", "brigadier:integer", integer(1, 64 * 36), true)
      ])
    ])
  ]),
  // Vanilla's /locate structure <structure>; the client lists every
  // structure, the server answers for the ones this world has
  literal("locate", false, [
    literal("structure", false, [
      argument("structure", "minecraft:resource_key", resourceKey("minecraft:worldgen/structure"), true)
    ])
  ]),
  literal("heal", true),
  literal("fly", true),
  literal("kit", true),
  literal("day", true),
  literal("night", true),
  literal("stats", true),
  literal("keepinv", true),
  literal("toolbreak", true),
  literal("difficulty", true, ["peaceful", "easy", "normal", "hard"].map(d => literal(d, true))),
  literal("dim", false, ["overworld", "nether", "end"].map(d => literal(d, true))),
  literal("tp", false, [
    argument("location", "minecraft:vec3", [], true),
    argument("player", "minecraft:entity", ONE_PLAYER, true, [argument("location", "minecraft:vec3", [], true)])
  ]),
  literal("kick", false, [argument("player", "minecraft:entity", ONE_PLAYER, true)]),
  literal("seed", true),
  literal("newworld", true, [argument("seed", "brigadier:integer", integer(), true)]),
  literal("restoreworld", true)
];

// Item name fingerprints, indexed by item ID
function fnv1a (s) {
  let h = 0x811c9dc5;
  for (const byte of Buffer.from(s, "utf8")) { h ^= byte; h = Math.imul(h, 0x01000193) >>> 0; }
  return h >>> 0;
}
const items = registries["minecraft:item"].entries;
const itemNames = [];
for (const name in items) itemNames[items[name].protocol_id] = name.replace("minecraft:", "");
if (itemNames.some(n => n === undefined)) throw new Error("Item IDs aren't contiguous");
const hashes = itemNames.map(fnv1a);
const seen = new Map();
hashes.forEach((h, id) => {
  if (seen.has(h)) throw new Error(`Fingerprint collision: ${itemNames[seen.get(h)]} / ${itemNames[id]}`);
  seen.set(h, id);
});

function cArray (bytes, perLine = 16) {
  const lines = [];
  for (let i = 0; i < bytes.length; i += perLine) {
    lines.push("  " + bytes.slice(i, i + perLine).map(b => "0x" + b.toString(16).padStart(2, "0")).join(", "));
  }
  return lines.join(",\n");
}

const ownerTree = serializeTree(owner);
const basicTree = serializeTree(everyone);
const playerTree = serializeTree(vanilla);

const header = `// Generated by build_commands.js. Don't edit; rerun the script instead.
#ifndef H_COMMAND_DATA
#define H_COMMAND_DATA

#include <stdint.h>

// Declare Commands payloads (everything after the packet ID)
extern const uint8_t commands_owner[${ownerTree.length}];
extern const uint8_t commands_owner_basic[${basicTree.length}];
extern const uint8_t commands_player[${playerTree.length}];

// FNV-1a of every item name without "minecraft:", indexed by item ID
#define ITEM_NAME_COUNT ${hashes.length}
extern const uint32_t item_name_hash[ITEM_NAME_COUNT];

#endif
`;

const source = `// Generated by build_commands.js from notchian/generated/reports/registries.json.
// Don't edit; rerun the script instead.
#include "command_data.h"

const uint8_t commands_owner[${ownerTree.length}] = {
${cArray(ownerTree)}
};

const uint8_t commands_owner_basic[${basicTree.length}] = {
${cArray(basicTree)}
};

const uint8_t commands_player[${playerTree.length}] = {
${cArray(playerTree)}
};

const uint32_t item_name_hash[ITEM_NAME_COUNT] = {
${hashes.map(h => "0x" + h.toString(16).padStart(8, "0")).reduce((lines, h, i) => {
  if (i % 8 === 0) lines.push([]);
  lines[lines.length - 1].push(h);
  return lines;
}, []).map(l => "  " + l.join(", ")).join(",\n")}
};
`;

fs.writeFileSync(path.join(__dirname, "include/command_data.h"), header);
fs.writeFileSync(path.join(__dirname, "src/command_data.c"), source);
console.log(`Wrote command trees (owner ${ownerTree.length} B, owner before !op ${basicTree.length} B, player ${playerTree.length} B) and ${hashes.length} item fingerprints (${hashes.length * 4} B)`);
