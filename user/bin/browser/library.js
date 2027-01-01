/*
 * The part of what pages can use that is easier to write as a script. Every page with scripts runs
 * it first. Nothing in here is visible outside, except for what is added to an object at the end of
 * each part.
 */

'use strict';
const window = globalThis, document = window.document;

/* --- Helpers */
const define = (object, members) => {
    const all = Object.getOwnPropertyDescriptors(members);
    for (const name of Reflect.ownKeys(all)) {
        all[name].enumerable = false;
        Object.defineProperty(object, name, all[name]);
    }
    return object;
};
const fail = () => Promise.reject(new TypeError('this browser does not support it'));
const nothing = () => {};
const later = work => setTimeout(work, 0);

/* Something that events can happen to, with functions such as `onload`. */
class Target extends EventTarget {
    happen(type, details) {
        const event = Object.assign(new Event(type), details);
        const handler = this['on' + type];
        if (typeof handler === 'function') handler.call(this, event);
        this.dispatchEvent(event);
    }
}

/* --- Lists */
const list = Array.prototype;
for (const type of [NodeList, HTMLCollection, DOMTokenList]) {
    const members = { entries: list.entries, keys: list.keys, values: list.values,
                      forEach: list.forEach, [Symbol.iterator]: list[Symbol.iterator] };
    if (type === HTMLCollection) delete members.forEach;
    define(type.prototype, members);
}
define(DOMTokenList.prototype, {
    item(index) { return this[index] ?? null; },
    supports() { return false; },
});
define(CSSStyleDeclaration.prototype, { item(index) { return this[index] ?? ''; } });

/* --- Addresses */
const pattern =
    /^([a-z][a-z0-9+.\-]*:)(?:\/\/(?:([^\/?#@]*)@)?([^\/?#:]*)(?::(\d*))?)?([^?#]*)(\?[^#]*)?(#.*)?$/i;
const split = address => {
    const [, protocol = '', user = '', hostname = '', port = '', pathname = '', search = '',
           hash = ''] = pattern.exec(address) ?? [];
    return { protocol, user, hostname, port, pathname, search, hash,
             has: address.startsWith('//', protocol.length) };
};
const join = p => p.protocol + (p.has ? '//' + (p.user && p.user + '@') + p.hostname +
                                        (p.port && ':' + p.port) : '') +
                         p.pathname + p.search + p.hash;
const origin = address => {
    const p = split(address);
    return p.protocol === 'http:' || p.protocol === 'https:'
        ? p.protocol + '//' + p.hostname + (p.port && ':' + p.port) : 'null';
};
const mark = (sign, value) => {
    value = String(value);
    return value === '' || value === sign ? '' : value.startsWith(sign) ? value : sign + value;
};
/* Add properties for the parts of an address to something that has all of it. */
const addParts = (prototype, read, write) => {
    const part = (name, get, set) => Object.defineProperty(prototype, name, {
        get() { const p = split(read(this)); return get(p); },
        set(value) { const p = split(read(this)); set(p, String(value)); write(this, join(p)); },
        configurable: true, enumerable: true,
    });
    part('protocol', p => p.protocol || ':', (p, v) => p.protocol = v.replace(/:*$/, ':'));
    part('username', p => p.user.split(':')[0], nothing);
    part('password', p => p.user.split(':')[1] ?? '', nothing);
    part('host', p => p.hostname + (p.port && ':' + p.port),
         (p, v) => [p.hostname, p.port = ''] = v.split(':'));
    part('hostname', p => p.hostname, (p, v) => p.hostname = v);
    part('port', p => p.port, (p, v) => p.port = v);
    part('pathname', p => p.pathname, (p, v) => p.pathname = mark('/', v) || '/');
    part('search', p => p.search === '?' ? '' : p.search, (p, v) => p.search = mark('?', v));
    part('hash', p => p.hash === '#' ? '' : p.hash, (p, v) => p.hash = mark('#', v));
    Object.defineProperty(prototype, 'origin', { get() { return origin(read(this)); },
                                                 configurable: true, enumerable: true });
};

const encode = text => encodeURIComponent(text).replace(/%20/g, '+')
    .replace(/[!'()~]/g, c => '%' + c.charCodeAt(0).toString(16).toUpperCase());
const decode = text => {
    text = text.replace(/\+/g, ' ');
    try { return decodeURIComponent(text); } catch { return text; }
};

/* Names with values, as in an address or a form. */
let refill; /* gives Pairs other ones without telling anybody */
class Pairs {
    #pairs = [];
    #changed;
    static { refill = (object, pairs) => { object.#pairs = pairs; }; }
    constructor(pairs, changed = nothing) { this.#pairs = pairs; this.#changed = changed; }
    #change(pairs) { this.#pairs = pairs; this.#changed(); }
    append(name, value) { this.#change([...this.#pairs, [String(name), String(value)]]); }
    delete(name) { this.#change(this.#pairs.filter(pair => pair[0] !== String(name))); }
    get(name) { return this.#pairs.find(pair => pair[0] === String(name))?.[1] ?? null; }
    getAll(name) { return this.#pairs.filter(p => p[0] === String(name)).map(p => p[1]); }
    has(name) { return this.#pairs.some(pair => pair[0] === String(name)); }
    set(name, value) {
        const index = this.#pairs.findIndex(pair => pair[0] === String(name));
        if (index < 0) return this.append(name, value);
        this.#change(this.#pairs.filter((p, i) => i <= index || p[0] !== String(name))
            .map((p, i) => i === index ? [p[0], String(value)] : p));
    }
    sort() { this.#change([...this.#pairs].sort((a, b) => a[0] < b[0] ? -1 : a[0] > b[0] ? 1 : 0)); }
    get size() { return this.#pairs.length; }
    forEach(work, self) { for (const [name, value] of this) work.call(self, value, name, this); }
    *entries() { for (const pair of this.#pairs) yield [...pair]; }
    *keys() { for (const pair of this.#pairs) yield pair[0]; }
    *values() { for (const pair of this.#pairs) yield pair[1]; }
    [Symbol.iterator]() { return this.entries(); }
}

const readPairs = from => {
    if (from === undefined || from === null) return [];
    if (typeof from === 'object') {
        const pairs = typeof from[Symbol.iterator] === 'function' ? [...from]
                                                                  : Object.entries(from);
        return pairs.map(([name, value]) => [String(name), String(value)]);
    }
    return String(from).replace(/^\?/, '').split('&').filter(part => part !== '').map(part => {
        const end = part.indexOf('=');
        return end < 0 ? [decode(part), '']
                       : [decode(part.slice(0, end)), decode(part.slice(end + 1))];
    });
};

class URLSearchParams extends Pairs {
    constructor(from, changed) {
        super(readPairs(from), typeof changed === 'function' ? changed : undefined);
    }
    toString() {
        return [...this].map(([name, value]) => encode(name) + '=' + encode(value)).join('&');
    }
}

class URL {
    #address;
    #params;
    constructor(address, base) { this.#set(URL.#resolve(address, base)); }
    static #resolve(address, base) {
        let start;
        if (base !== undefined && (start = native.resolve(String(base))) === null)
            throw new TypeError('Invalid base URL: ' + base);
        const result = native.resolve(String(address), start);
        if (result === null) throw new TypeError('Invalid URL: ' + address);
        return result;
    }
    #set(address) {
        this.#address = address;
        if (this.#params) refill(this.#params, readPairs(this.search));
    }
    static canParse(address, base) {
        try { return !!URL.#resolve(address, base); } catch { return false; }
    }
    static parse(address, base) { try { return new URL(address, base); } catch { return null; } }
    static createObjectURL() { throw new TypeError('this browser does not support it'); }
    static revokeObjectURL() {}
    get href() { return this.#address; }
    set href(value) { this.#set(URL.#resolve(value)); }
    get searchParams() {
        return this.#params ??= new URLSearchParams(this.search, () => {
            const p = split(this.#address);
            p.search = mark('?', this.#params.toString());
            this.#address = join(p);
        });
    }
    toString() { return this.#address; }
    toJSON() { return this.#address; }
}
addParts(URL.prototype, url => url.href, (url, value) => url.href = value);

for (const type of [HTMLAnchorElement, HTMLAreaElement]) {
    addParts(type.prototype, link => link.href, (link, value) => link.href = value);
    define(type.prototype, { toString() { return this.href; } });
}
Object.defineProperty(HTMLAnchorElement.prototype, 'text', {
    get() { return this.textContent; }, set(value) { this.textContent = value; } });

/* --- Where we are */
const location = {
    get href() { return native.address(); },
    set href(value) { native.go(String(value)); },
    assign(address) { native.go(String(address)); },
    replace(address) { native.replace(String(address)); },
    reload() { native.goBy(0); },
    toString() { return native.address(); },
};
addParts(location, () => native.address(), (object, value) => native.go(value));
for (const object of [window, document])
    Object.defineProperty(object, 'location', { get() { return location; },
                                                set(value) { location.href = value; } });

const states = new Map();
const show = (state, address, instead) => {
    state = structuredClone(state);
    native[instead ? 'showInstead' : 'show'](String(address ?? native.address()));
    states.set(native.entry(), state);
};
const history = {
    get length() { return native.entries(); },
    get state() { return states.get(native.entry()) ?? null; },
    scrollRestoration: 'auto',
    pushState(state, title, address) { show(state, address, false); },
    replaceState(state, title, address) { show(state, address, true); },
    back() { native.goBy(-1); },
    forward() { native.goBy(1); },
    go(steps = 0) { native.goBy(steps); },
};

/* --- What scripts print */
const describe = (value, depth = 0) => {
    if (typeof value === 'string') return depth ? JSON.stringify(value) : value;
    if (typeof value === 'function') return '[function ' + (value.name || 'without a name') + ']';
    if (typeof value !== 'object' || value === null) return String(value);
    if (value instanceof Error) return value.stack ? String(value.stack) : String(value);
    if (value instanceof Node) {
        return value.nodeType === 1 ? value.cloneNode().outerHTML : value.nodeName;
    }
    if (value instanceof Date || value instanceof RegExp) return String(value);
    if (depth > 2) return Array.isArray(value) ? '[...]' : '{...}';
    const inside = item => describe(item, depth + 1);
    if (Array.isArray(value) || value instanceof Set)
        return '[' + Array.from(value).slice(0, 100).map(inside).join(', ') + ']';
    const pairs = value instanceof Map ? [...value] : Object.entries(value);
    const parts = pairs.slice(0, 100).map(([name, item]) => name + ': ' + inside(item));
    return '{' + parts.join(', ') + '}';
};
let indent = '';
const print = (...values) => {
    if (typeof values[0] === 'string' && /%[sdifoOc]/.test(values[0]) && values.length > 1) {
        const format = values.shift();
        values.unshift(format.replace(/%([sdifoOc%])/g, (all, type) => {
            if (type === '%') return '%';
            if (values.length === 0) return all;
            const value = values.shift();
            return type === 'c' ? '' : type === 'd' || type === 'i' ? String(Math.trunc(value))
                                                                    : describe(value);
        }));
    }
    native.print(indent + values.map(value => describe(value)).join(' '));
};
const counts = {}, times = {};
const console = {
    log: print, info: print, debug: print, warn: print, error: print, dir: value => print(value),
    dirxml: print, table: value => print(value),
    trace(...values) { print('Trace:', ...values); },
    assert(is, ...values) { if (!is) print('Assertion failed:', ...values); },
    count(name = 'default') { print(`${name}: ${counts[name] = (counts[name] ?? 0) + 1}`); },
    countReset(name = 'default') { delete counts[name]; },
    time(name = 'default') { times[name] = native.now(); },
    timeLog(name = 'default', ...values) {
        print(`${name}: ${native.now() - times[name]} ms`, ...values);
    },
    timeEnd(name = 'default') { console.timeLog(name); delete times[name]; },
    group(...values) { print(...values); indent += '  '; },
    groupCollapsed(...values) { console.group(...values); },
    groupEnd() { indent = indent.slice(2); },
    clear: nothing,
};

/* --- The browser */
const agent = 'Mozilla/5.0 (inFlux) browser/1.0';
const navigator = {
    userAgent: agent, appName: 'Netscape', appCodeName: 'Mozilla', appVersion: agent.slice(8),
    product: 'Gecko', productSub: '20030107', vendor: '', vendorSub: '', platform: 'inFlux x86_64',
    language: 'en-US', languages: Object.freeze(['en-US', 'en']), onLine: true, cookieEnabled: true,
    hardwareConcurrency: 1, maxTouchPoints: 0, webdriver: false, doNotTrack: null, plugins: [],
    mimeTypes: [], javaEnabled() { return false; }, sendBeacon() { return false; },
    vibrate() { return false; },
    clipboard: { writeText: fail, readText: fail, write: fail, read: fail },
};
const performance = {
    now: () => native.now(), timeOrigin: Date.now(), timing: { navigationStart: Date.now() },
    navigation: { type: 0 }, mark: nothing, measure: nothing, clearMarks: nothing,
    clearMeasures: nothing, getEntries: () => [], getEntriesByName: () => [],
    getEntriesByType: () => [],
};
const crypto = {
    getRandomValues(array) {
        const bytes = new Uint8Array(array.buffer, array.byteOffset, array.byteLength);
        for (let i = 0; i < bytes.length; i++) bytes[i] = native.randomByte();
        return array;
    },
    randomUUID() {
        const bytes = Array.from(crypto.getRandomValues(new Uint8Array(16)));
        bytes[6] = bytes[6] & 15 | 64;
        bytes[8] = bytes[8] & 63 | 128;
        return bytes.map((byte, i) => (i === 4 || i === 6 || i === 8 || i === 10 ? '-' : '') +
                                      byte.toString(16).padStart(2, '0')).join('');
    },
};

const digits = 'ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/';
const btoa = text => {
    text = String(text);
    const result = [];
    for (let i = 0; i < text.length; i += 3) {
        const codes = [0, 1, 2].map(j => i + j < text.length ? text.charCodeAt(i + j) : 0);
        if (codes.some(code => code > 255))
            throw new Error('InvalidCharacterError: btoa() only takes characters of one byte');
        const bits = codes[0] << 16 | codes[1] << 8 | codes[2];
        result.push(digits[bits >> 18], digits[bits >> 12 & 63],
                    i + 1 < text.length ? digits[bits >> 6 & 63] : '=',
                    i + 2 < text.length ? digits[bits & 63] : '=');
    }
    return result.join('');
};
const atob = text => {
    text = String(text).replace(/[\t\n\f\r ]/g, '');
    if (text.length % 4 === 0) text = text.replace(/==?$/, '');
    if (text.length % 4 === 1 || /[^A-Za-z0-9+\/]/.test(text))
        throw new Error('InvalidCharacterError: this text is not in base64');
    const result = [];
    let bits = 0, count = 0;
    for (const c of text) {
        bits = (bits << 6 | digits.indexOf(c)) & 0xFFFF;
        count += 6;
        if (count >= 8) {
            count -= 8;
            result.push(String.fromCharCode(bits >> count & 255));
        }
    }
    return result.join('');
};

/* --- Texts as bytes. Only UTF-8 is known */
class TextEncoder {
    get encoding() { return 'utf-8'; }
    encode(text = '') {
        const bytes = [];
        for (const c of String(text).toWellFormed()) {
            const code = c.codePointAt(0);
            if (code < 0x80) { bytes.push(code); continue; }
            const more = code < 0x800 ? 1 : code < 0x10000 ? 2 : 3;
            bytes.push([0xC0, 0xE0, 0xF0][more - 1] | code >> 6 * more);
            for (let i = more - 1; i >= 0; i--) bytes.push(0x80 | code >> 6 * i & 0x3F);
        }
        return new Uint8Array(bytes);
    }
}
class TextDecoder {
    constructor(encoding = 'utf-8') {
        if (!/^(utf-?8|unicode-1-1-utf-8)$/i.test(String(encoding).trim()))
            throw new RangeError('only UTF-8 is known here');
    }
    get encoding() { return 'utf-8'; }
    decode(source) {
        if (source === undefined) return '';
        const bytes = ArrayBuffer.isView(source)
            ? new Uint8Array(source.buffer, source.byteOffset, source.byteLength)
            : new Uint8Array(source);
        const result = [];
        for (let i = 0; i < bytes.length;) {
            const first = bytes[i++];
            const more = first < 0x80 ? 0 : first >= 0xF0 && first < 0xF5 ? 3
                       : first >= 0xE0 && first < 0xF0 ? 2 : first >= 0xC2 && first < 0xE0 ? 1 : -1;
            let code = more > 0 ? first & 0x3F >> more : first, count = 0;
            while (count < more && (bytes[i] & 0xC0) === 0x80) {
                code = code << 6 | bytes[i++] & 0x3F;
                count++;
            }
            const isWrong = count !== more || code > 0x10FFFF || (code >= 0xD800 && code < 0xE000) ||
                            (more === 2 && code < 0x800) || (more === 3 && code < 0x10000);
            result.push(isWrong ? '\uFFFD' : String.fromCodePoint(code));
        }
        return result.join('').replace(/^\uFEFF/, '');
    }
}

/* --- Conditions of style sheets */
const queries = new Set();
class MediaQueryList extends Target {
    #last;
    #handler = null;
    constructor(media) {
        super();
        this.media = media;
        this.#last = this.matches;
    }
    get matches() { return native.fits(this.media); }
    get onchange() { return this.#handler; }
    set onchange(work) { queries.add(this); this.#handler = work; }
    addEventListener(...values) { queries.add(this); super.addEventListener(...values); }
    addListener(work) { this.addEventListener('change', work); }
    removeListener(work) { this.removeEventListener('change', work); }
    look() {
        const now = this.matches;
        if (now === this.#last) return;
        this.#last = now;
        this.happen('change', { matches: now, media: this.media });
    }
}
window.addEventListener('resize', () => { for (const query of queries) query.look(); });
const CSS = {
    supports(name, value) {
        if (value === undefined) {
            const parts = /^\s*\(?\s*([\w\-]+)\s*:\s*(.+?)\s*\)?\s*$/.exec(name);
            if (!parts) return false;
            [, name, value] = parts;
        }
        const { style } = document.createElement('div');
        style[name] = value;
        return !!style[name];
    },
    escape: text => String(text).replace(/[^\w\-\u0080-\uffff]/g, '\\$&')
        .replace(/^(-?)(\d)/, (all, sign, digit) => `${sign}\\3${digit} `),
};

/* --- The network, which scripts cannot use */
class XMLHttpRequest extends Target {
    readyState = 0; status = 0; statusText = ''; responseText = ''; response = ''; responseURL = '';
    responseType = ''; responseXML = null; timeout = 0; withCredentials = false;
    upload = new Target();
    open() { this.readyState = 1; this.happen('readystatechange'); }
    setRequestHeader() {}
    overrideMimeType() {}
    getResponseHeader() { return null; }
    getAllResponseHeaders() { return ''; }
    abort() { this.readyState = 0; }
    send() {
        later(() => {
            if (this.readyState !== 1) return;
            this.readyState = 4;
            this.happen('readystatechange');
            this.happen('error');
            this.happen('loadend');
        });
    }
}
['UNSENT', 'OPENED', 'HEADERS_RECEIVED', 'LOADING', 'DONE'].forEach((name, number) => {
    XMLHttpRequest[name] = XMLHttpRequest.prototype[name] = number;
});
const fetch = () => Promise.reject(new TypeError('Failed to fetch: scripts cannot load files here'));
class AbortSignal extends Target {
    aborted = false; reason = undefined; onabort = null;
    throwIfAborted() { if (this.aborted) throw this.reason; }
}
class AbortController {
    signal = new AbortSignal();
    abort(reason = new Error('AbortError: this has been stopped')) {
        if (this.signal.aborted) return;
        this.signal.aborted = true;
        this.signal.reason = reason;
        this.signal.happen('abort');
    }
}

/* --- Those that watch elements */
class IntersectionObserver {
    #work; #waiting = []; #targets = new Set();
    constructor(work, options = {}) {
        this.#work = work;
        this.root = options.root ?? null;
        this.rootMargin = options.rootMargin ?? '0px';
        this.thresholds = [options.threshold ?? 0].flat();
    }
    /* Everything counts as being seen, so that nothing waits for it in vain. */
    observe(target) {
        if (this.#targets.has(target)) return;
        this.#targets.add(target);
        if (this.#waiting.push(target) > 1) return;
        later(() => {
            const entries = this.takeRecords();
            if (entries.length > 0) this.#work.call(this, entries, this);
        });
    }
    unobserve(target) {
        this.#targets.delete(target);
        this.#waiting = this.#waiting.filter(other => other !== target);
    }
    disconnect() { this.#targets.clear(); this.#waiting = []; }
    takeRecords() {
        const targets = this.#waiting;
        this.#waiting = [];
        return targets.map(target => {
            const area = target.getBoundingClientRect();
            return { target, isIntersecting: true, isVisible: true, intersectionRatio: 1,
                     time: native.now(), boundingClientRect: area, intersectionRect: area,
                     rootBounds: null };
        });
    }
}
const sizes = new Set();
class ResizeObserver {
    #work; #targets = new Map();
    constructor(work) { this.#work = work; }
    observe(target) { this.#targets.set(target, ''); sizes.add(this); later(() => this.look()); }
    unobserve(target) { this.#targets.delete(target); }
    disconnect() { this.#targets.clear(); sizes.delete(this); }
    look() {
        const entries = [];
        for (const [target, before] of this.#targets) {
            const { width, height } = target.getBoundingClientRect();
            if (before === `${width} ${height}`) continue;
            this.#targets.set(target, `${width} ${height}`);
            const size = [{ inlineSize: width, blockSize: height }];
            entries.push({ target, contentRect: { x: 0, y: 0, left: 0, top: 0, right: width,
                                                  bottom: height, width, height },
                           contentBoxSize: size, borderBoxSize: size });
        }
        if (entries.length > 0) this.#work.call(this, entries, this);
    }
}
window.addEventListener('resize', () => { for (const observer of sizes) observer.look(); });
class MutationObserver {
    observe() {}
    disconnect() {}
    takeRecords() { return []; }
}
class PerformanceObserver extends MutationObserver {}

/* --- More about elements */
const elementsOf = (node, ...tags) => [...node.children].filter(e => tags.includes(e.localName));
const addRow = (parent, tag, items, index = -1) => {
    if (index > items.length) throw new RangeError('there is no such place in the table');
    const element = document.createElement(tag), before = index < 0 ? null : items[index] ?? null;
    (before ? before.parentNode : parent).insertBefore(element, before);
    return element;
};
const body = table => {
    const bodies = elementsOf(table, 'tbody');
    return bodies.at(-1) ?? table.appendChild(document.createElement('tbody'));
};
define(HTMLTableElement.prototype, {
    get tBodies() { return elementsOf(this, 'tbody'); },
    get tHead() { return elementsOf(this, 'thead')[0] ?? null; },
    get tFoot() { return elementsOf(this, 'tfoot')[0] ?? null; },
    get caption() { return elementsOf(this, 'caption')[0] ?? null; },
    get rows() {
        const inside = tag => elementsOf(this, tag).flatMap(part => elementsOf(part, 'tr'));
        return [...inside('thead'), ...elementsOf(this, 'tr', 'tbody').flatMap(
            part => part.localName === 'tr' ? [part] : elementsOf(part, 'tr')), ...inside('tfoot')];
    },
    insertRow(index) { return addRow(body(this), 'tr', this.rows, index); },
    deleteRow(index) { this.rows.at(index)?.remove(); },
    createTHead() { return this.tHead ?? addRow(this, 'thead', [...this.children], 0); },
    createTBody() { return addRow(this, 'tbody', []); },
    createTFoot() { return this.tFoot ?? addRow(this, 'tfoot', []); },
    createCaption() { return this.caption ?? addRow(this, 'caption', [...this.children], 0); },
});
define(HTMLTableSectionElement.prototype, {
    get rows() { return elementsOf(this, 'tr'); },
    insertRow(index) { return addRow(this, 'tr', this.rows, index); },
    deleteRow(index) { this.rows.at(index)?.remove(); },
});
define(HTMLTableRowElement.prototype, {
    get cells() { return elementsOf(this, 'td', 'th'); },
    get rowIndex() { return this.closest('table')?.rows.indexOf(this) ?? -1; },
    get sectionRowIndex() { return elementsOf(this.parentNode, 'tr').indexOf(this); },
    insertCell(index) { return addRow(this, 'td', this.cells, index); },
    deleteCell(index) { this.cells.at(index)?.remove(); },
});
define(HTMLTableCellElement.prototype, {
    get cellIndex() { return this.parentNode?.cells?.indexOf(this) ?? -1; },
});

define(HTMLSelectElement.prototype, {
    get length() { return this.options.length; },
    get selectedOptions() { return [...this.options].filter(option => option.selected); },
    get type() { return this.multiple ? 'select-multiple' : 'select-one'; },
    item(index) { return this.options[index] ?? null; },
    add(option, before = null) {
        if (typeof before === 'number') before = this.options[before] ?? null;
        (before ? before.parentNode : this).insertBefore(option, before);
    },
    remove(index) {
        if (index === undefined) Element.prototype.remove.call(this);
        else this.options[index]?.remove();
    },
    [Symbol.iterator]() { return this.options[Symbol.iterator](); },
});
const isMissing = field => {
    if (!field.required || field.disabled) return false;
    if (field.type === 'checkbox') return !field.checked;
    if (field.type === 'radio') {
        return !(field.form ?? document).querySelector(
            `input[type=radio][name="${CSS.escape(field.name)}"]:checked`);
    }
    return field.value === '';
};
const validity = field => {
    const valueMissing = isMissing(field), customError = !!messages.get(field);
    const typeMismatch = field.type === 'email' && field.value !== '' &&
                         !/^[^\s@]+@[^\s@]+$/.test(field.value);
    let patternMismatch = false;
    if (field.pattern && field.value !== '') {
        try { patternMismatch = !new RegExp(`^(?:${field.pattern})$`).test(field.value); } catch {}
    }
    return { valueMissing, customError, typeMismatch, patternMismatch,
             valid: !(valueMissing || customError || typeMismatch || patternMismatch) };
};
const messages = new WeakMap();
const fields = {
    get validity() { return validity(this); },
    get validationMessage() {
        return messages.get(this) || (this.checkValidity() ? '' : 'This field is not right.');
    },
    get willValidate() { return !this.disabled; },
    setCustomValidity(message) { messages.set(this, String(message)); },
    checkValidity() { return validity(this).valid; },
    reportValidity() {
        const isValid = this.checkValidity();
        if (!isValid) this.focus();
        return isValid;
    },
    get labels() {
        return [...document.querySelectorAll('label')].filter(label => label.control === this);
    },
};
for (const type of [HTMLInputElement, HTMLSelectElement, HTMLTextAreaElement, HTMLButtonElement])
    define(type.prototype, fields);
define(HTMLTextAreaElement.prototype, {
    get type() { return 'textarea'; },
    get defaultValue() { return this.textContent; },
    set defaultValue(value) { this.textContent = value; },
    get textLength() { return this.value.length; },
});
const step = (field, steps) => {
    field.value = String(+((+field.value || 0) + steps * (+field.step || 1)).toPrecision(12));
};
define(HTMLInputElement.prototype, {
    get valueAsNumber() { return this.value === '' ? NaN : Number(this.value); },
    set valueAsNumber(value) { this.value = String(value); },
    stepUp(steps = 1) { step(this, steps); },
    stepDown(steps = 1) { step(this, -steps); },
    files: null, list: null, indeterminate: false,
});
define(HTMLFormElement.prototype, {
    get length() { return this.elements.length; },
    checkValidity() { return [...this.elements].every(field => field.checkValidity?.() ?? true); },
    reportValidity() {
        return [...this.elements].every(field => field.reportValidity?.() ?? true);
    },
    [Symbol.iterator]() { return this.elements[Symbol.iterator](); },
});
class FormData extends Pairs {
    constructor(form, button) {
        const pairs = [];
        for (const field of form?.elements ?? []) {
            const { name, type } = field;
            const isButton = ['submit', 'button', 'reset', 'image'].includes(type);
            if (!name || field.disabled || (isButton && field !== button) ||
                (['checkbox', 'radio'].includes(type) && !field.checked))
                continue;
            pairs.push([name, field.value]);
        }
        super(pairs);
    }
}

define(HTMLDialogElement.prototype, {
    returnValue: '',
    show() { this.open = true; },
    showModal() { this.open = true; },
    close(value) {
        if (!this.open) return;
        this.open = false;
        if (value !== undefined) this.returnValue = String(value);
        later(() => this.dispatchEvent(new Event('close')));
    },
});
class CSSStyleSheet {
    #owner;
    constructor(owner) { this.#owner = owner; }
    get ownerNode() { return this.#owner ?? null; }
    get href() { return this.#owner?.href || null; }
    get cssRules() { return []; }
    get rules() { return []; }
    insertRule(rule) { if (this.#owner) native.addRule(this.#owner, rule); return 0; }
    addRule(selector, style) { return this.insertRule(`${selector} { ${style} }`); }
    deleteRule() {}
}
const sheets = new WeakMap();
for (const type of [HTMLStyleElement, HTMLLinkElement]) {
    define(type.prototype, {
        get sheet() {
            if (!sheets.has(this)) sheets.set(this, new CSSStyleSheet(this));
            return sheets.get(this);
        },
    });
}
Object.defineProperty(HTMLScriptElement.prototype, 'text', {
    get() { return this.textContent; }, set(value) { this.textContent = value; } });

define(HTMLElement.prototype, {
    get innerText() {
        let text = '';
        const add = node => {
            for (const child of node.childNodes) {
                if (child.nodeType === 3) {
                    text += child.data.replace(/\s+/g, ' ');
                } else if (child.localName === 'br') {
                    text += '\n';
                } else if (child.nodeType === 1 &&
                           !['script', 'style', 'template'].includes(child.localName)) {
                    const style = getComputedStyle(child).display;
                    if (style === 'none' && this.isConnected) continue;
                    const isBlock = !/inline|table-cell|contents/.test(style);
                    if (isBlock && text && !text.endsWith('\n')) text += '\n';
                    add(child);
                    if (isBlock && text && !text.endsWith('\n')) text += '\n';
                }
            }
        };
        add(this);
        return text.replace(/ *\n */g, '\n').trim();
    },
    set innerText(value) {
        this.textContent = '';
        String(value).split(/\r\n|\r|\n/).forEach((line, index) => {
            if (index > 0) this.append(document.createElement('br'));
            if (line !== '') this.append(line);
        });
    },
    get outerText() { return this.innerText; },
    /* These are for elements that are not there in this browser. */
    getContext() { return null; },
    play: fail, pause: nothing, load: nothing,
    canPlayType() { return ''; },
});
const scroll = name => function (...values) {
    if (this === document.documentElement || this === document.body) window[name](...values);
};
define(Element.prototype, {
    hasAttributes() { return this.attributes.length > 0; },
    getAttributeNode(name) { return [...this.attributes].find(a => a.name === name) ?? null; },
    scrollTo: scroll('scrollTo'), scroll: scroll('scrollTo'), scrollBy: scroll('scrollBy'),
    hasPointerCapture() { return false; },
    setPointerCapture: nothing, releasePointerCapture: nothing,
    requestFullscreen: fail, getAnimations() { return []; },
    animate() {
        return Object.assign(new Target(), { finished: Promise.resolve(), cancel: nothing,
                                             play: nothing, pause: nothing, finish: nothing });
    },
});
define(Node.prototype, {
    isEqualNode(other) {
        if (!other || other.nodeType !== this.nodeType) return false;
        return this.nodeType === 1 ? this.outerHTML === other.outerHTML
                                   : this.textContent === other.textContent;
    },
});
for (const type of [HTMLLinkElement, HTMLAnchorElement])
    define(type.prototype, { get relList() { return { supports: () => false, add: nothing }; } });

class NodeFilter {
    static SHOW_ALL = 0xFFFFFFFF; static SHOW_ELEMENT = 1; static SHOW_TEXT = 4;
    static SHOW_COMMENT = 128; static FILTER_ACCEPT = 1; static FILTER_REJECT = 2;
    static FILTER_SKIP = 3;
}
class TreeWalker {
    #nodes = []; #index = 0;
    constructor(root, show, filter) {
        const test = typeof filter === 'function' ? filter : filter?.acceptNode?.bind(filter);
        const add = (node, isRoot) => {
            const isShown = show >>> node.nodeType - 1 & 1;
            const result = isRoot || (isShown && test) ? (isRoot ? 1 : test(node)) : isShown ? 1 : 3;
            if (result === 2) return;
            if (result === 1 || result === true) this.#nodes.push(node);
            for (const child of node.childNodes) add(child, false);
        };
        add(root, true);
        this.root = root;
    }
    get currentNode() { return this.#nodes[this.#index]; }
    set currentNode(node) { this.#index = Math.max(0, this.#nodes.indexOf(node)); }
    #move(index) {
        if (index < 0 || index >= this.#nodes.length) return null;
        return this.#nodes[this.#index = index];
    }
    nextNode() { return this.#move(this.#index + 1); }
    previousNode() { return this.#move(this.#index - 1); }
    firstChild() {
        const next = this.#nodes[this.#index + 1];
        return next && this.currentNode.contains(next) ? this.nextNode() : null;
    }
    parentNode() {
        let node = this.currentNode;
        while ((node = node.parentNode)) {
            const index = this.#nodes.indexOf(node);
            if (index >= 0) return this.#move(index);
        }
        return null;
    }
}

const read = text => {
    const body = document.createElement('body');
    body.innerHTML = text;
    return body;
};
class DOMParser {
    parseFromString(text) {
        const body = read(text);
        const title = body.querySelector('title')?.textContent ?? '';
        return {
            body, title, documentElement: body, head: null, nodeType: 9,
            getElementById: id => body.querySelector('#' + CSS.escape(id)),
            querySelector: selector => body.querySelector(selector),
            querySelectorAll: selector => body.querySelectorAll(selector),
            getElementsByTagName: name => body.getElementsByTagName(name),
            getElementsByClassName: name => body.getElementsByClassName(name),
        };
    }
}

/* --- The document */
const selection = {
    rangeCount: 0, isCollapsed: true, anchorNode: null, focusNode: null, type: 'None',
    removeAllRanges: nothing, addRange: nothing, collapse: nothing, selectAllChildren: nothing,
    toString() { return ''; },
};
const range = () => ({
    collapsed: true, setStart: nothing, setEnd: nothing, selectNode: nothing,
    selectNodeContents: nothing, collapse: nothing, detach: nothing,
    getBoundingClientRect: () => ({ x: 0, y: 0, left: 0, top: 0, right: 0, bottom: 0, width: 0,
                                    height: 0 }),
    createContextualFragment(text) {
        const template = document.createElement('template');
        template.innerHTML = text;
        return template.content;
    },
    toString: () => '',
});
const walk = (root, show = NodeFilter.SHOW_ALL, filter = null) => new TreeWalker(root, show, filter);
define(document, {
    get URL() { return native.address(); },
    get documentURI() { return native.address(); },
    get baseURI() { return native.base(); },
    get domain() { return location.hostname; },
    get defaultView() { return window; },
    get styleSheets() {
        return [...document.querySelectorAll('style, link[rel~=stylesheet]')].map(e => e.sheet);
    },
    get dir() { return document.documentElement.dir; },
    get doctype() { return { name: 'html', publicId: '', systemId: '' }; },
    get lastModified() { return new Date().toLocaleString(); },
    referrer: '', characterSet: 'UTF-8', charset: 'UTF-8', inputEncoding: 'UTF-8',
    contentType: 'text/html', compatMode: 'CSS1Compat', hidden: false, visibilityState: 'visible',
    designMode: 'off', fullscreenElement: null, fullscreenEnabled: false,
    fonts: { ready: Promise.resolve(), status: 'loaded', load: () => Promise.resolve([]),
             check: () => true, add: nothing, addEventListener: nothing },
    implementation: { hasFeature: () => true,
                      createHTMLDocument: () => new DOMParser().parseFromString('') },
    hasFocus() { return true; },
    execCommand() { return false; },
    queryCommandSupported() { return false; },
    getSelection() { return selection; },
    createRange: range,
    createTreeWalker: walk,
    createNodeIterator: walk,
    elementsFromPoint(x, y) {
        const result = [];
        for (let e = document.elementFromPoint(x, y); e; e = e.parentElement) result.push(e);
        return result;
    },
    createEvent(name) {
        const type = { mouseevents: MouseEvent, mouseevent: MouseEvent, customevent: CustomEvent,
                       uievents: UIEvent, uievent: UIEvent, keyboardevent: KeyboardEvent };
        return new (type[String(name).toLowerCase()] ?? Event)('');
    },
});
/* What is in the page after it has been moved here keeps its place. */
Object.defineProperty(document, 'body', {
    get: Object.getOwnPropertyDescriptor(Document.prototype, 'body').get,
    set(value) { document.body.replaceWith(value); },
});

/* --- The window */
const elements = new Map();
const customElements = {
    define(name, type) { elements.set(name, type); },
    get(name) { return elements.get(name); },
    whenDefined(name) { return elements.has(name) ? Promise.resolve(elements.get(name))
                                                  : new Promise(nothing); },
    upgrade: nothing,
};
const open = (address, target) => {
    if (address && ['_self', '_top', '_parent'].includes(target)) location.href = address;
    return null;
};
const postMessage = data => {
    data = structuredClone(data);
    later(() => window.dispatchEvent(new MessageEvent('message', {
        data, origin: origin(native.address()) })));
};
define(window, {
    window, self: window, top: window, parent: window, frames: window, history, console, navigator,
    clientInformation: navigator, performance, crypto, atob, btoa, CSS, fetch, customElements, open,
    postMessage, name: '', closed: false, opener: null, frameElement: null, length: 0,
    event: undefined,
    status: '', isSecureContext: native.address().startsWith('https:'), crossOriginIsolated: false,
    get origin() { return origin(native.address()); },
    matchMedia: media => new MediaQueryList(String(media)),
    getSelection: () => selection,
    requestIdleCallback: work => setTimeout(
        () => work({ didTimeout: false, timeRemaining: () => 10 }), 1),
    cancelIdleCallback: number => clearTimeout(number),
    reportError: error => print(error),
    focus: nothing, blur: nothing,
    URL, URLSearchParams, FormData, MediaQueryList, XMLHttpRequest, AbortSignal, AbortController,
    IntersectionObserver, ResizeObserver, MutationObserver, PerformanceObserver, CSSStyleSheet,
    NodeFilter, TreeWalker, DOMParser, TextEncoder, TextDecoder,
    Audio: function Audio(source) {
        const audio = document.createElement('audio');
        if (source !== undefined) audio.setAttribute('src', source);
        return audio;
    },
});
Object.defineProperty(window, 'origin', {
    set(value) { Object.defineProperty(window, 'origin', { value, writable: true }); } });

/* What Object.prototype.toString() says. */
for (const name of Object.getOwnPropertyNames(window)) {
    const type = /^[A-Z]/.test(name) ? window[name] : undefined;
    if (typeof type === 'function' &&
        (type.prototype instanceof Event || type.prototype instanceof EventTarget ||
         [Event, NodeList, HTMLCollection, DOMTokenList, Storage].includes(type)))
        Object.defineProperty(type.prototype, Symbol.toStringTag,
                              { value: name, configurable: true });
}
Object.defineProperty(window, Symbol.toStringTag, { value: 'Window', configurable: true });
