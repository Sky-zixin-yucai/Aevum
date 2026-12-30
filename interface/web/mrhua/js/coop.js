(function () {
    'use strict';

    var REPO = 'D:\\Aevum';

    var KW = ('if else for while do switch case default return break continue goto sizeof typedef struct union enum static extern const ' +
        'volatile register inline void int float double char short long unsigned signed bool true false NULL ' +
        '__global__ __device__ __host__ __shared__ __constant__ __launch_bounds__ __restrict__ __inline__ __forceinline__ ' +
        'dim3 cudaError_t size_t FILE class namespace template typename public private protected virtual override new delete this ' +
        'nullptr using auto throw try catch').split(/\s+/);

    var TYPE = 'void int float double char short long unsigned signed bool size_t dim3 FILE cudaError_t'.split(/\s+/);

    var el = {};
    var curPath = '';
    var selected = null;
    var pinText = '';
    var loadedOnce = false;
    var curText = '';
    var DIR_KEY = 'mr.coop.dir';

    function recallDir() {
        try {
            return localStorage.getItem(DIR_KEY) || '';
        } catch (e) {
            return '';
        }
    }

    function rememberDir(dir) {
        try {
            if (dir) localStorage.setItem(DIR_KEY, dir);
        } catch (e) {
            /* 存不下就不存，不提示 */
        }
    }

    function $(id) { return document.getElementById(id); }

    function cache() {
        el.win = $('win-coop');
        el.dir = $('co-dir');
        el.browse = $('co-browse');
        el.list = $('co-filelist');
        el.code = $('co-code');
        el.status = $('co-status');
        el.edit = $('co-edit');
        el.save = $('co-save');
        el.editor = $('co-editor');
        el.hl = $('co-hl');
        el.wrap = $('co-editor-wrap');
        el.main = document.querySelector('#win-coop .co-main');
    }

    function shortPath(p) {
        var s = String(p || '').replace(/\//g, '\\');
        if (s.toLowerCase().indexOf(REPO.toLowerCase()) === 0) {
            var rest = s.slice(REPO.length).replace(/^\\+/, '');
            return rest || '.';
        }
        return s;
    }

    function absPath(p) {
        var s = String(p || '').replace(/\//g, '\\');
        if (/^[a-zA-Z]:\\/.test(s)) return s;
        s = s.replace(/^\.\\/, '');
        return REPO + '\\' + s;
    }

    function baseName(p) {
        var s = String(p || '').replace(/\\/g, '/');
        return s.slice(s.lastIndexOf('/') + 1);
    }

    function joinPath(dir, name) {
        return String(dir).replace(/[\\/]+$/, '') + '\\' + name;
    }

    function parentPath(p) {
        var s = String(p || '').replace(/[\\/]+$/, '');
        var i = s.lastIndexOf('\\');
        return i > 0 ? s.slice(0, i) : s;
    }

    function setStatus(text, kind) {
        if (!el.status) return;
        el.status.textContent = text || '';
        el.status.style.color = kind === 'error' ? '#e57373' : (kind === 'success' ? '#81c784' : '');
    }

    function esc(s) {
        return String(s).replace(/&/g, '&amp;').replace(/</g, '&lt;').replace(/>/g, '&gt;');
    }

    function highlight(line, inBlock) {
        var out = '';
        var i = 0;
        var n = line.length;

        if (inBlock) {
            var end0 = line.indexOf('*/');
            if (end0 < 0) {
                return { html: '<span class="t-c">' + esc(line) + '</span>', inBlock: true };
            }
            out += '<span class="t-c">' + esc(line.slice(0, end0 + 2)) + '</span>';
            i = end0 + 2;
            inBlock = false;
        }

        while (i < n) {
            var c1 = line.charAt(i);
            var c2 = line.substr(i, 2);

            if (c2 === '/*') {
                var end = line.indexOf('*/', i + 2);
                if (end < 0) {
                    out += '<span class="t-c">' + esc(line.slice(i)) + '</span>';
                    return { html: out, inBlock: true };
                }
                out += '<span class="t-c">' + esc(line.slice(i, end + 2)) + '</span>';
                i = end + 2;
                continue;
            }

            if (c2 === '//') {
                out += '<span class="t-c">' + esc(line.slice(i)) + '</span>';
                return { html: out, inBlock: inBlock };
            }

            if (c1 === '"' || c1 === "'") {
                var j = i + 1;
                while (j < n) {
                    if (line.charAt(j) === '\\') { j += 2; continue; }
                    if (line.charAt(j) === c1) { j += 1; break; }
                    j += 1;
                }
                out += '<span class="t-s">' + esc(line.slice(i, j)) + '</span>';
                i = j;
                continue;
            }

            if (c1 === '#') {
                out += '<span class="t-p">' + esc(line.slice(i)) + '</span>';
                return { html: out, inBlock: inBlock };
            }

            if (/[A-Za-z_]/.test(c1)) {
                var k = i;
                while (k < n && /[A-Za-z0-9_]/.test(line.charAt(k))) k += 1;
                var word = line.slice(i, k);
                if (KW.indexOf(word) >= 0) {
                    out += '<span class="t-k">' + word + '</span>';
                } else if (line.charAt(k) === '(') {
                    out += '<span class="t-f">' + word + '</span>';
                } else if (TYPE.indexOf(word) >= 0) {
                    out += '<span class="t-t">' + word + '</span>';
                } else {
                    out += esc(word);
                }
                i = k;
                continue;
            }

            if (/[0-9]/.test(c1)) {
                var m = i;
                while (m < n && /[0-9a-fA-FxX.eE+\-]/.test(line.charAt(m))) m += 1;
                out += '<span class="t-n">' + esc(line.slice(i, m)) + '</span>';
                i = m;
                continue;
            }

            out += esc(c1);
            i += 1;
        }

        return { html: out, inBlock: inBlock };
    }

    function highlightAll(text) {
        var inBlock = false;
        return String(text).split('\n').map(function (line) {
            var r = highlight(line.replace(/\r$/, ''), inBlock);
            inBlock = r.inBlock;
            return r.html;
        }).join('\n');
    }

    function markActive(path) {
        var name = baseName(path);
        var all = document.querySelectorAll('#co-filelist > div');
        Array.prototype.forEach.call(all, function (d) {
            d.classList.remove('co-active');
            if (d.textContent.replace(/^[·▸⬑]\s*/, '').trim() === name) d.classList.add('co-active');
        });
    }

    function pin(text) {
        pinText = text || '';
        if (!pinText) return;
        try {
            if (navigator.clipboard && navigator.clipboard.writeText) {
                navigator.clipboard.writeText(pinText).catch(function () {});
            }
        } catch (e) {
            /* 剪贴板不可用就不复制，界面不显示任何东西 */
        }
    }

    function render(text) {
        var lines = String(text).split('\n');
        if (lines.length > 1 && lines[lines.length - 1] === '') lines.pop();

        var frag = document.createDocumentFragment();
        var inBlock = false;
        selected = null;

        lines.forEach(function (line, i) {
            var row = document.createElement('div');
            row.className = 'co-row';

            var no = document.createElement('span');
            no.className = 'co-no';
            no.textContent = String(i + 1);

            var tx = document.createElement('span');
            tx.className = 'co-tx';
            var r = highlight(line.replace(/\r$/, ''), inBlock);
            inBlock = r.inBlock;
            tx.innerHTML = r.html || ' ';

            row.appendChild(no);
            row.appendChild(tx);

            row.onclick = function () {
                if (selected && selected !== row) selected.classList.remove('co-sel');
                selected = row;
                row.classList.add('co-sel');
                pin(baseName(curPath) + ':' + (i + 1));
            };

            frag.appendChild(row);
        });

        el.code.textContent = '';
        el.code.appendChild(frag);
        el.code.scrollTop = 0;
    }

    async function loadDir(dir) {
        try {
            setStatus('读取目录…', 'info');
            var resp = await fetch('/api/file/list', {
                method: 'POST',
                headers: { 'Content-Type': 'application/json' },
                body: JSON.stringify({ path: dir })
            });
            var data = await resp.json();
            if (!data.success) {
                setStatus('列目录失败：' + (data.error || '未知原因'), 'error');
                return;
            }

            el.dir.value = shortPath(data.path || dir);
            el.list.textContent = '';

            var up = document.createElement('div');
            up.className = 'co-up';
            up.textContent = '⬑ 上一级';
            up.onclick = function () {
                var p = parentPath(absPath(el.dir.value));
                if (p.length < REPO.length) return;
                el.dir.value = shortPath(p);
                loadDir(p);
            };
            el.list.appendChild(up);

            (data.items || []).forEach(function (item) {
                var row = document.createElement('div');
                row.className = 'co-item';
                row.textContent = (item.is_dir ? '▸ ' : '· ') + item.name;
                row.title = item.name;
                row.onclick = function () {
                    var target = joinPath(absPath(el.dir.value), item.name);
                    if (item.is_dir) {
                        el.dir.value = shortPath(target);
                        loadDir(target);
                    } else {
                        openFile(target);
                    }
                };
                el.list.appendChild(row);
            });

            rememberDir(data.path || dir);
            setStatus(items_count(data) + ' 项', 'info');
        } catch (e) {
            setStatus('列目录失败：' + e.message, 'error');
        }
    }

    function items_count(data) {
        return (data.items || []).length;
    }

    async function openFile(path) {
        try {
            setStatus('读取…', 'info');
            var resp = await fetch('/api/file/read', {
                method: 'POST',
                headers: { 'Content-Type': 'application/json' },
                body: JSON.stringify({ path: path })
            });
            var data = await resp.json();
            if (!data.success) {
                setStatus('读文件失败：' + (data.error || '未知原因'), 'error');
                return;
            }
            curPath = path;
            curText = data.content || '';
            if (el.editor) el.editor.value = curText;
            markActive(path);
            render(curText);
            setStatus('', 'info');
        } catch (e) {
            setStatus('读文件失败：' + e.message, 'error');
        }
    }

    function syncHL() {
        if (!el.hl || !el.editor) return;
        el.hl.innerHTML = highlightAll(el.editor.value) + '\n';
        el.hl.scrollTop = el.editor.scrollTop;
        el.hl.scrollLeft = el.editor.scrollLeft;
    }

    function enterEdit() {
        if (!curPath) {
            setStatus('先打开一个文件', 'error');
            return;
        }
        if (el.main) el.main.style.display = 'none';
        el.wrap.style.display = 'flex';
        el.wrap.style.flexDirection = 'column';
        el.edit.textContent = '退出';
        el.editor.value = curText;
        syncHL();
        el.editor.focus();
        el.editor.selectionStart = 0;
        el.editor.selectionEnd = 0;
        el.editor.scrollTop = 0;
    }

    function exitEdit() {
        el.wrap.style.display = 'none';
        if (el.main) el.main.style.display = '';
        el.edit.textContent = '编辑';
    }

    async function saveFile() {
        if (!curPath) return;
        try {
            setStatus('保存中…', 'info');
            var resp = await fetch('/api/file/write', {
                method: 'POST',
                headers: { 'Content-Type': 'application/json' },
                body: JSON.stringify({ path: curPath, content: el.editor.value })
            });
            var data = await resp.json();
            if (!data.success) {
                setStatus('保存失败：' + (data.error || '未知原因'), 'error');
                return;
            }
            await openFile(curPath);
            exitEdit();
            setStatus('已保存（原文件已留 .bak）', 'success');
        } catch (e) {
            setStatus('保存失败：' + e.message, 'error');
        }
    }

    function mount() {
        cache();
        if (!el.win) return false;
        if (el.win.__coopBound) return true;
        el.win.__coopBound = true;

        watchShow();

        if (el.browse) el.browse.addEventListener('click', function () { loadDir(absPath(el.dir.value.trim())); });
        if (el.edit) el.edit.addEventListener('click', function () {
            if (el.wrap && el.wrap.style.display === 'flex') exitEdit();
            else enterEdit();
        });
        if (el.save) el.save.addEventListener('click', saveFile);
        if (el.editor) {
            el.editor.addEventListener('input', syncHL);
            el.editor.addEventListener('scroll', syncHL);
            el.editor.addEventListener('keydown', function (ev) {
                if (ev.key === 'Tab') {
                    ev.preventDefault();
                    var s = el.editor.selectionStart;
                    var e = el.editor.selectionEnd;
                    var v = el.editor.value;
                    el.editor.value = v.slice(0, s) + '    ' + v.slice(e);
                    el.editor.selectionStart = el.editor.selectionEnd = s + 4;
                    syncHL();
                }
            });
        }

        setStatus('', 'info');
        return true;
    }

    function watchShow() {
        if (!el.win || el.win.__coopWatch) return;
        el.win.__coopWatch = true;
        var mo = new MutationObserver(function () {
            if (el.win.classList.contains('active')) autoLoad();
        });
        mo.observe(el.win, { attributes: true, attributeFilter: ['class'] });
        if (el.win.classList.contains('active')) autoLoad();
    }

    function autoLoad() {
        if (loadedOnce) return;
        loadedOnce = true;
        var gone = recallDir() || REPO;
        el.dir.value = shortPath(gone);
        loadDir(absPath(el.dir.value));
    }

    function open(dir) {
        if (!mount()) return;
        el.win.classList.add('active');
        if (dir) el.dir.value = shortPath(absPath(dir));
        autoLoad();
    }

    window.MrCoop = { mount: mount, open: open };

    function start() {
        if (mount()) return;
        var tries = 0;
        (function tick() {
            if (mount()) return;
            if (++tries >= 200) return;
            setTimeout(tick, 100);
        })();
    }

    if (document.readyState === 'loading') {
        document.addEventListener('DOMContentLoaded', start);
    } else {
        start();
    }
})();
