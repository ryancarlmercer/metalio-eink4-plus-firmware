// Opens an Anki deck (.apkg) in the phone's browser and turns it into the text file the reader's flashcards use.
// Served by "From your phone" and loaded only when such a file is chosen. No libraries: the zip, zstd and SQLite
// parts read just what a deck needs. Sound and pictures stay behind.
// ankiDeck(file) -> { text, cards, pictures, letters }; throws an Error with a message for the reader's owner.
'use strict';
const ankiDeck = (() => {
  const fail = m => { throw new Error(m); };
  const utf8 = new TextDecoder();

  // ---- zip: only the collection is read, so a deck with a gigabyte of sound is fine ----
  async function unzip(file) {
    const part = async (a, b) => new Uint8Array(await file.slice(a, b).arrayBuffer());
    const v = b => new DataView(b.buffer, b.byteOffset, b.byteLength);
    const from = Math.max(0, file.size - 65557), tail = await part(from, file.size), t = v(tail);
    let e = tail.length - 22;
    while (e >= 0 && t.getUint32(e, true) !== 0x06054b50) e--;
    if (e < 0) fail('this is not an Anki deck');
    const at = t.getUint32(e + 16, true), dir = await part(at, at + t.getUint32(e + 12, true)), d = v(dir), found = {};
    for (let p = 0; p + 46 <= dir.length && d.getUint32(p, true) === 0x02014b50;) {
      const nl = d.getUint16(p + 28, true), name = utf8.decode(dir.subarray(p + 46, p + 46 + nl));
      found[name] = { how: d.getUint16(p + 10, true), size: d.getUint32(p + 20, true), full: d.getUint32(p + 24, true), off: d.getUint32(p + 42, true) };
      p += 46 + nl + d.getUint16(p + 30, true) + d.getUint16(p + 32, true);
    }
    const name = ['collection.anki21b', 'collection.anki21', 'collection.anki2'].find(n => found[n]);
    if (!name) fail('there is no Anki collection in it');
    const f = found[name], h = v(await part(f.off, f.off + 30)), start = f.off + 30 + h.getUint16(26, true) + h.getUint16(28, true);
    let data = await part(start, start + f.size);
    if (f.how === 8) data = inflate(data, f.full);
    else if (f.how !== 0) fail('it is packed in a way this page does not know');
    return name.endsWith('b') || (data[0] === 0x28 && data[1] === 0xb5) ? unzstd(data) : data;
  }

  // ---- deflate (RFC 1951): not every phone's browser offers its own to a page without https ----
  function inflate(src, size) {
    const out = new Uint8Array(size), order = [16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15];
    let p = 0, hold = 0, have = 0, n = 0;
    const get = k => { while (have < k) { if (p > src.length + 4) fail('the deck is damaged'); hold |= (src[p++] || 0) << have; have += 8; } const r = hold & ((1 << k) - 1); hold >>>= k; have -= k; return r; };
    const table = lens => {                                // every 15-bit start -> length and symbol
      const t = new Uint16Array(32768), count = Array(16).fill(0), next = [];
      for (const l of lens) if (l) count[l]++;
      for (let l = 1, c = 0; l < 16; l++) { next[l] = c; c = c + count[l] << 1; }
      lens.forEach((l, s) => {
        if (!l) return;
        let c = next[l]++, r = 0;
        for (let i = 0; i < l; i++, c >>= 1) r = r << 1 | c & 1;
        for (; r < 32768; r += 1 << l) t[r] = l << 9 | s;
      });
      return t;
    };
    const read = t => { while (have < 15) { hold |= (src[p++] || 0) << have; have += 8; } const e = t[hold & 32767], l = e >> 9; if (!l || p > src.length + 4) fail('the deck is damaged'); hold >>>= l; have -= l; return e & 511; };
    for (let last = 0; !last;) {
      last = get(1);
      const type = get(2);
      if (type === 0) {
        p -= have >> 3; hold = have = 0;                   // back to whole bytes
        const k = src[p] | src[p + 1] << 8;
        if (n + k > size || p + 4 + k > src.length) fail('the deck is damaged');
        out.set(src.subarray(p + 4, p + 4 + k), n); p += 4 + k; n += k;
        continue;
      }
      if (type === 3) fail('the deck is damaged');
      let lens = [...Array(144).fill(8), ...Array(112).fill(9), ...Array(24).fill(7), ...Array(8).fill(8)], dist = Array(30).fill(5);
      if (type === 2) {
        const nl = get(5) + 257, nd = get(5) + 1, nc = get(4) + 4, cl = Array(19).fill(0), all = [];
        for (let i = 0; i < nc; i++) cl[order[i]] = get(3);
        const t = table(cl);
        while (all.length < nl + nd) {
          const c = read(t);
          if (c < 16) all.push(c);
          else { const v = c === 16 ? all[all.length - 1] : 0; for (let k = c === 16 ? 3 + get(2) : c === 17 ? 3 + get(3) : 11 + get(7); k; k--) all.push(v); }
        }
        lens = all.slice(0, nl); dist = all.slice(nl, nl + nd);
      }
      const tl = table(lens), td = table(dist);
      for (let c; (c = read(tl)) !== 256;) {
        if (c < 256) { if (n >= size) fail('the deck is damaged'); out[n++] = c; continue; }
        c -= 257;
        const e = c < 8 || c === 28 ? 0 : (c >> 2) - 1, len = c === 28 ? 258 : c < 8 ? c + 3 : ((4 + (c & 3)) << e) + 3 + get(e);
        const d = read(td), x = d < 4 ? 0 : (d >> 1) - 1, off = d < 4 ? d + 1 : ((2 + (d & 1)) << x) + 1 + get(x);
        if (off > n || n + len > size) fail('the deck is damaged');
        for (let i = 0; i < len; i++, n++) out[n] = out[n - off];
      }
    }
    if (n !== size) fail('the deck is damaged');
    return out;
  }

  // ---- zstd (RFC 8878), without dictionaries ----
  function unzstd(src) {
    let out = new Uint8Array(Math.max(1 << 20, src.length * 4)), n = 0, p = 0;
    const room = k => { if (n + k > out.length) { const b = new Uint8Array(Math.max(out.length * 2, n + k)); b.set(out.subarray(0, n)); out = b; } };
    const log2 = x => 31 - Math.clz32(x), le = (a, k) => { let r = 0; for (let i = k - 1; i >= 0; i--) r = r * 256 + src[a + i]; return r; };
    // reads bits from the end of src[a..b) backwards
    function back(a, b) {
      let bit = (b - a) * 8 - 8 + log2(src[b - 1] || fail('the deck is damaged'));
      return {
        get left() { return bit; },
        get(k) {
          let r = 0;
          bit -= k;
          for (let i = 0; i < k;) {                        // bits before the start count as zeros
            const at = bit + i;
            if (at < 0) { i += Math.min(-at, k - i); continue; }
            const o = at & 7, take = Math.min(8 - o, k - i);
            r += ((src[a + (at >> 3)] >> o) & ((1 << take) - 1)) * 2 ** i;
            i += take;
          }
          return r;
        },
      };
    }
    function fseTable(norm, al) {
      const size = 1 << al, sym = new Uint8Array(size), nb = new Uint8Array(size), base = new Uint16Array(size), next = norm.map(c => c < 0 ? 1 : c);
      let high = size - 1, pos = 0;
      norm.forEach((c, s) => { if (c < 0) sym[high--] = s; });
      norm.forEach((c, s) => { for (let i = 0; i < c; i++) { sym[pos] = s; do pos = (pos + (size >> 1) + (size >> 3) + 3) & (size - 1); while (pos > high); } });
      for (let i = 0; i < size; i++) { const x = next[sym[i]]++; nb[i] = al - log2(x); base[i] = (x << nb[i]) - size; }
      return { al, sym, nb, base };
    }
    function fseHead(a, max) {                             // -> table, and where it ends
      let bit = a * 8;
      const get = k => { let r = 0; for (let i = 0; i < k; i++, bit++) r |= (src[bit >> 3] >> (bit & 7) & 1) << i; return r; };
      const al = get(4) + 5, norm = [];
      if (al > max) fail('the deck is damaged');
      let left = (1 << al) + 1;
      while (left > 1) {
        const bits = log2(left) + 1, low = (1 << bits) - 1 - left;
        let x = get(bits - 1);
        if (x >= low) { if (get(1)) x += 1 << (bits - 1); if (x >= 1 << (bits - 1)) x -= low; }
        const c = x - 1;
        norm.push(c);
        left -= Math.abs(c);
        if (c === 0) for (let r; ;) { r = get(2); for (let i = 0; i < r; i++) norm.push(0); if (r < 3) break; }
      }
      return [fseTable(norm, al), (bit + 7) >> 3];
    }
    function huffman(a) {
      const h = src[a++], w = [];
      if (h >= 128) { for (let i = 0; i < h - 127; i++) w.push(i & 1 ? src[a + (i >> 1)] & 15 : src[a + (i >> 1)] >> 4); a += (h - 126) >> 1; }
      else {
        const [t, q] = fseHead(a, 6), b = back(q, a + h), s = [b.get(t.al), b.get(t.al)];
        for (let k = 0; ; k ^= 1) {
          w.push(t.sym[s[k]]);
          if (b.left < t.nb[s[k]]) { w.push(t.sym[s[k ^ 1]]); break; }
          s[k] = t.base[s[k]] + b.get(t.nb[s[k]]);
        }
        a += h;
      }
      let sum = 0;
      for (const x of w) if (x) sum += 1 << (x - 1);
      const bits = log2(sum) + 1;
      w.push(log2((1 << bits) - sum) + 1);
      const sym = new Uint8Array(1 << bits), len = new Uint8Array(1 << bits);
      let at = 0;
      for (let x = 1; x <= bits; x++) w.forEach((y, s) => { if (y === x) { sym.fill(s, at, at + (1 << (x - 1))); len.fill(bits + 1 - x, at, at + (1 << (x - 1))); at += 1 << (x - 1); } });
      return [{ bits, sym, len }, a];
    }
    function huffRead(t, a, b, o, k) {
      const r = back(a, b);
      let s = r.get(t.bits);
      const mask = (1 << t.bits) - 1;
      for (let i = 0; i < k; i++) { const l = t.len[s]; o[i] = t.sym[s]; s = ((s << l) & mask) | r.get(l); }
    }
    const LL = [[4, 3, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 1, 1, 1, 2, 2, 2, 2, 2, 2, 2, 2, 2, 3, 2, 1, 1, 1, 1, 1, -1, -1, -1, -1], 6, 9],
      OF = [[1, 1, 1, 1, 1, 1, 2, 2, 2, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, -1, -1, -1, -1, -1], 5, 8],
      ML = [[1, 4, 3, 2, 2, 2, 2, 2, 2, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, -1, -1, -1, -1, -1, -1, -1], 6, 9];
    const llBits = [...Array(16).fill(0), 1, 1, 1, 1, 2, 2, 3, 3, 4, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16], llBase = [], mlBase = [],
      mlBits = [...Array(32).fill(0), 1, 1, 1, 1, 2, 2, 3, 3, 4, 4, 5, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16];
    // each code starts where the one before it ends, but for the last ones, which are powers of two
    llBits.forEach((b, i) => llBase.push(i < 25 ? (i ? llBase[i - 1] + (1 << llBits[i - 1]) : 0) : 1 << b));
    mlBits.forEach((b, i) => mlBase.push(i < 43 ? (i ? mlBase[i - 1] + (1 << mlBits[i - 1]) : 3) : (1 << b) + 3));
    while (p + 4 < src.length) {
      const magic = le(p, 4);
      if (magic >= 0x184d2a50 && magic <= 0x184d2a5f) { p += 8 + le(p + 4, 4); continue; }
      if (magic !== 0xfd2fb528) fail('the deck is damaged');
      const fh = src[p + 4], single = fh >> 5 & 1, fcs = [single, 2, 4, 8][fh >> 6];
      p += 5 + (single ? 0 : 1);
      if (fh & 3) fail('it is packed in a way this page does not know');
      if (fcs > 2) room(le(p, fcs));
      p += fcs;
      let huff = null, tabs = [null, null, null], reps = [1, 4, 8];
      for (let last = 0; !last;) {
        const bh = le(p, 3), type = bh >> 1 & 3, size = bh >> 3;
        last = bh & 1; p += 3;
        if (p + (type === 1 ? 1 : size) > src.length || type === 3) fail('the deck is damaged');
        if (type === 0) { room(size); out.set(src.subarray(p, p + size), n); n += size; p += size; continue; }
        if (type === 1) { room(size); out.fill(src[p++], n, n + size); n += size; continue; }
        const end = p + size, lt = src[p] & 3, sf = src[p] >> 2 & 3;
        let lits, regen;
        if (lt < 2) {
          const k = sf === 1 ? 2 : sf === 3 ? 3 : 1;
          regen = le(p, k) >> (k === 1 ? 3 : 4); p += k;
          if (lt) lits = new Uint8Array(regen).fill(src[p++]); else { lits = src.subarray(p, p + regen); p += regen; }
        } else {
          const k = sf < 2 ? 3 : sf + 2, b = sf < 2 ? 10 : sf === 2 ? 14 : 18, x = Math.floor(le(p, k) / 16), m = 2 ** b;
          regen = x % m;
          const stop = (p += k) + Math.floor(x / m);
          if (lt === 2) [huff, p] = huffman(p);
          lits = new Uint8Array(regen);
          if (sf === 0) huffRead(huff, p, stop, lits, regen);
          else {
            const part = (regen + 3) >> 2, s = [le(p, 2), le(p + 2, 2), le(p + 4, 2)];
            let a = p + 6;
            for (let i = 0; i < 4; i++) { const b2 = i < 3 ? a + s[i] : stop; huffRead(huff, a, b2, lits.subarray(i * part), i < 3 ? part : regen - 3 * part); a = b2; }
          }
          p = stop;
        }
        let nseq = src[p++], l = 0;
        if (nseq > 127) nseq = nseq < 255 ? (nseq - 128 << 8) + src[p++] : (p += 2, le(p - 2, 2) + 0x7f00);
        if (nseq) {
          const modes = src[p++];
          [LL, OF, ML].forEach((d, i) => {
            const m = modes >> (6 - 2 * i) & 3;
            if (m === 0) tabs[i] = fseTable(d[0], d[1]);
            else if (m === 1) tabs[i] = { al: 0, sym: [src[p++]], nb: [0], base: [0] };
            else if (m === 2) [tabs[i], p] = fseHead(p, d[2]);
          });
          const [tl, to, tm] = tabs, b = back(p, end);
          let sl = b.get(tl.al), so = b.get(to.al), sm = b.get(tm.al);
          for (let i = 0; i < nseq; i++) {
            const oc = to.sym[so], ov = 2 ** oc + b.get(oc), mc = tm.sym[sm], ml = mlBase[mc] + b.get(mlBits[mc]), lc = tl.sym[sl], ll = llBase[lc] + b.get(llBits[lc]);
            let off;
            if (ov > 3) { off = ov - 3; reps = [off, reps[0], reps[1]]; }
            else {
              const k = ov - 1 + (ll === 0 ? 1 : 0);
              off = k === 3 ? reps[0] - 1 : reps[k];
              if (k) reps = k === 1 ? [off, reps[0], reps[2]] : [off, reps[0], reps[1]];
            }
            room(ll + ml);
            out.set(lits.subarray(l, l + ll), n); n += ll; l += ll;
            if (off > n || off < 1) fail('the deck is damaged');
            if (off >= ml) { out.copyWithin(n, n - off, n - off + ml); n += ml; } else for (let j = 0; j < ml; j++, n++) out[n] = out[n - off];
            if (i < nseq - 1) { sl = tl.base[sl] + b.get(tl.nb[sl]); sm = tm.base[sm] + b.get(tm.nb[sm]); so = to.base[so] + b.get(to.nb[so]); }
          }
        }
        room(lits.length - l); out.set(lits.subarray(l), n); n += lits.length - l;
        p = end;
      }
      if (fh & 4) p += 4;
    }
    return out.subarray(0, n);
  }

  // ---- SQLite: whole tables, in order ----
  function sqlite(b) {
    if (utf8.decode(b.subarray(0, 15)) !== 'SQLite format 3') fail('the deck is damaged');
    const d = new DataView(b.buffer, b.byteOffset, b.byteLength), ps = d.getUint16(16) === 1 ? 65536 : d.getUint16(16), use = ps - b[20];
    const varint = p => { let r = 0; for (let i = 0; i < 8; i++) { const c = b[p++]; r = r * 128 + (c & 127); if (c < 128) return [r, p]; } return [r * 256 + b[p++], p]; };
    function record(p, size, index) {                      // the values of one row, its overflow pages gathered first
      const max = index ? Math.floor((use - 12) * 64 / 255) - 23 : use - 35, min = Math.floor((use - 12) * 32 / 255) - 23;
      let a = b, o = p;
      if (size > max) {
        let k = min + (size - min) % (use - 4);
        if (k > max) k = min;
        a = new Uint8Array(size); o = 0;
        a.set(b.subarray(p, p + k));
        for (let pg = d.getUint32(p + k); pg && k < size;) { const s = (pg - 1) * ps, m = Math.min(use - 4, size - k); a.set(b.subarray(s + 4, s + 4 + m), k); k += m; pg = d.getUint32(s); }
      }
      const vi = q => { let r = 0, c; do { c = a[q++]; r = r * 128 + (c & 127); } while (c > 127); return [r, q]; };
      const row = [], v = new DataView(a.buffer, a.byteOffset, a.byteLength);
      let [hl, q] = vi(o), body = o + hl;
      while (q < o + hl) {
        let t;
        [t, q] = vi(q);
        if (t === 0 || t >= 8 && t < 12) row.push(t === 0 ? null : t - 8);
        else if (t < 7) { let x = v.getInt8(body); for (let i = 1; i < [0, 1, 2, 3, 4, 6, 8][t]; i++) x = x * 256 + a[body + i]; row.push(x); body += [0, 1, 2, 3, 4, 6, 8][t]; }
        else if (t === 7) { row.push(v.getFloat64(body)); body += 8; }
        else { const n = t - 12 - (t & 1) >> 1, s = a.subarray(body, body + n); row.push(t & 1 ? utf8.decode(s) : s); body += n; }
      }
      return row;
    }
    function* rows(pg) {
      const s = (pg - 1) * ps, h = pg === 1 ? 100 : 0, t = b[s + h], n = d.getUint16(s + h + 3), inner = t === 5 || t === 2, index = t === 2 || t === 10;
      if (![2, 5, 10, 13].includes(t)) fail('the deck is damaged');
      for (let i = 0; i < n; i++) {
        let p = s + d.getUint16(s + h + (inner ? 12 : 8) + 2 * i), size, id = null;
        if (inner) { yield* rows(d.getUint32(p)); p += 4; if (!index) continue; }
        [size, p] = varint(p);
        if (!index) [id, p] = varint(p);
        yield [id, record(p, size, index)];
      }
      if (inner) yield* rows(d.getUint32(s + h + 8));
    }
    const roots = {};
    for (const [, r] of rows(1)) if (r[0] === 'table') roots[r[1]] = r[3];
    return { has: t => t in roots, table: t => rows(roots[t] || fail('the deck has no ' + t)) };
  }

  // ---- note types: { name, cloze, fields: [name], cards: [[front, back]] } by id ----
  function strings(b) {                                    // the text and number fields of a protobuf message
    const r = {};
    for (let p = 0; p < b.length;) {
      const vi = () => { let x = 0, m = 1, c; do { c = b[p++]; x += (c & 127) * m; m *= 128; } while (c > 127); return x; };
      const k = vi(), w = k % 8, f = Math.floor(k / 8);
      if (w === 0) r[f] = vi(); else if (w === 1) p += 8; else if (w === 5) p += 4;
      else if (w === 2) { const n = vi(); r[f] = utf8.decode(b.subarray(p, p + n)); p += n; } else break;
    }
    return r;
  }
  function noteTypes(db) {
    const m = {};
    if (db.has('notetypes')) {
      for (const [id, r] of db.table('notetypes')) m[id] = { cloze: strings(r[4])[1] === 1, fields: [], cards: [] };
      for (const [, r] of db.table('fields')) if (m[r[0]]) m[r[0]].fields[r[1]] = r[2];
      for (const [, r] of db.table('templates')) if (m[r[0]]) { const s = strings(r[5]); m[r[0]].cards[r[1]] = [s[1] || '', s[2] || '']; }
    }
    if (!Object.keys(m).length) for (const [, r] of db.table('col')) {
      const old = JSON.parse(r[9] || '{}');
      for (const id in old) {
        const t = m[id] = { cloze: old[id].type === 1, fields: [], cards: [] };
        old[id].flds.forEach((f, i) => { t.fields[f.ord ?? i] = f.name; });
        old[id].tmpls.forEach((c, i) => { t.cards[c.ord ?? i] = [c.qfmt, c.afmt]; });
      }
    }
    return m;
  }

  // ---- a card's two sides ----
  const empty = s => !s || !s.replace(/<(?!img)[^>]*>|&nbsp;|\s/gi, '');
  function cloze(s, no, front) {                           // {{c1::answer::hint}}, also one inside another
    for (let k = 0, was; k < 8 && s !== was; k++) {
      was = s;
      s = s.replace(/\{\{c([\d,]+)::((?:(?!\{\{c\d)[\s\S])*?)\}\}/g, (_, c, t) => {
        const i = t.indexOf('::'), a = i < 0 ? t : t.slice(0, i), hint = i < 0 ? '...' : t.slice(i + 2);
        return front && c.split(',').includes(String(no)) ? '[' + hint + ']' : a;
      });
    }
    return s;
  }
  function fill(tpl, f, ord, front) {
    tpl = tpl.replace(/<!--[\s\S]*?-->/g, '');
    for (let was; tpl !== was;) {
      was = tpl;
      tpl = tpl.replace(/\{\{([#^])\s*([^{}]+?)\s*\}\}((?:(?!\{\{[#^])[\s\S])*?)\{\{\/\s*\2\s*\}\}/g, (_, k, name, body) => {
        const c = /^c\d+$/.test(name) && !(name in f), full = c ? +name.slice(1) === ord + 1 : !empty(f[name]);
        return full === (k === '#') ? body : '';
      });
    }
    return tpl.replace(/\{\{\s*([^{}#^/][^{}]*?)\s*\}\}/g, (_, key) => {
      const p = key.split(':'), name = p.pop().trim(), v = f[name] ?? '';
      if (p.includes('type') && front) return '';
      return p.some(x => x.trim() === 'cloze' || x.trim() === 'cloze-only') ? cloze(v, ord + 1, front) : v;
    });
  }
  function tidy(s) {                                       // only what the reader understands is left of the HTML
    return s.replace(/<(style|script|audio|video|svg)\b[\s\S]*?<\/\1\s*>/gi, '').replace(/<!--[\s\S]*?-->/g, '').replace(/\[sound:[^\]]*\]/g, '')
      .replace(/<(\/?)([a-z][a-z0-9]*)\b[^>]*>/gi, (_, c, t) => { t = t.toLowerCase(); return /^(br|hr|img|div|p|li|tr|td|th|h[1-6])$/.test(t) ? '<' + (/^(td|th|h\d)$/.test(t) ? t : t === 'img' ? 'img' : c + t) + '>' : ''; })
      .replace(/\s+/g, ' ').replace(/^(\s|<\/?(br|div|p|hr)>)+|(\s|<\/?(br|div|p|hr)>)+$/g, '').trim();
  }
  function sides(note, type, ord) {
    const f = {}, v = note[6].split('\x1f'), t = type.cards[type.cloze ? 0 : ord];
    if (!t) return null;
    type.fields.forEach((name, i) => { f[name] = v[i] || ''; });
    f.Tags = f.Deck = f.Subdeck = f.CardFlag = f.Type = f.Card = f.FrontSide = '';
    let a = t[1];
    const rule = a.search(/<hr[^>]*answer[^>]*>/i);        // what comes before it repeats the question
    if (rule >= 0 && /\{\{\s*FrontSide\s*\}\}/.test(a.slice(0, rule))) a = a.slice(rule);
    return [tidy(fill(t[0], f, ord, true)), tidy(fill(a, f, ord, false))];
  }

  return async function (file) {
    const db = sqlite(await unzip(file)), types = noteTypes(db), notes = new Map(), cards = [];
    for (const [id, r] of db.table('notes')) notes.set(id, r);
    for (const [, r] of db.table('cards')) cards.push([r[7], r[1], r[3], r[6] === 0 ? r[8] : 0]);     // queue-independent: new cards by their place
    cards.sort((x, y) => x[3] - y[3] || x[1] - y[1] || x[2] - y[2]);
    const out = ['#separator:tab', '#html:true', '#guid column:1'];
    let n = 0, pictures = 0, letters = 0;
    const cell = s => /^"/.test(s) ? '"' + s.replace(/"/g, '""') + '"' : s;
    for (const [, nid, ord] of cards) {
      const note = notes.get(nid), type = note && types[note[2]], s = type && sides(note, type, ord);
      if (!s || !s[0]) continue;
      n++;
      if (/<img>/.test(s[0] + s[1])) pictures++;
      if (/[^\x00-\xff\u2010-\u2026\u20ac\u2190-\u2193\u00a0\u200b-\u200d\u2212\u2039\u203a]/.test(s[0] + s[1])) letters++;
      out.push(cell((note[1] + '-' + ord).replace(/\t/g, ' ')) + '\t' + cell(s[0]) + '\t' + cell(s[1]));
    }
    if (n === 1 && /update|newer version|latest version/i.test(out[3]) && /anki/i.test(out[3])) fail('it needs a newer way of opening: export it again in Anki');
    if (!n) fail('no cards in it');
    return { text: out.join('\n') + '\n', cards: n, pictures, letters };
  };
})();
if (typeof module !== 'undefined') module.exports = { ankiDeck };
