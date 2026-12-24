/**
 * 净室对话（一次性、整段上下文、本地不留痕）
 *
 * 只做三件事：
 *   1. 开一间：把人格发给 /api/chat/quiet/open，后端只放内存里。
 *   2. 聊：每句都把 session_id 发过去，后端拿整段上下文问模型。
 *   3. 烧：关窗 / 点 🔥 / 刷新页面离开，都发 /drop 让后端把那间房清掉。
 *
 * 刻意不做的事：不写 localStorage / sessionStorage / IndexedDB，不把对话
 * 塞进页面之外的任何地方；刷新就没了——这正是这扇窗存在的理由。
 */
(function () {
    'use strict';

    var API_OPEN = '/api/chat/quiet/open';
    var API_SAY = '/api/chat/quiet/say';
    var API_DROP = '/api/chat/quiet/drop';

    var sid = '';
    var busy = false;
    var abortCtl = null;
    var turns = 0;

    function $(id) { return document.getElementById(id); }

    function el(tag, cls, text) {
        var d = document.createElement(tag);
        if (cls) d.className = cls;
        if (text != null) d.textContent = text;
        return d;
    }

    function scrollDown() {
        var box = $('quiet-messages');
        if (box) box.scrollTop = box.scrollHeight;
    }

    function meta(text) {
        var m = $('quiet-meta');
        if (m) m.textContent = text;
    }

    function append(kind, text) {
        var box = $('quiet-messages');
        if (!box) return null;
        var node = el('div', 'q-msg ' + kind, text);
        box.appendChild(node);
        scrollDown();
        return node;
    }

    function showSetup() {
        $('quiet-setup').style.display = 'block';
        $('quiet-room').style.display = 'none';
        $('quiet-messages').textContent = '';
        $('quiet-input').value = '';
        turns = 0;
        meta('');
    }

    function showRoom() {
        $('quiet-setup').style.display = 'none';
        $('quiet-room').style.display = 'flex';
        setTimeout(function () { var i = $('quiet-input'); if (i) i.focus(); }, 80);
    }

    // ---- 关窗即焚 ----------------------------------------------------
    function burn(silent) {
        var mine = sid;
        sid = '';
        if (abortCtl) { try { abortCtl.abort(); } catch (e) {} abortCtl = null; }
        if (!mine) return Promise.resolve();
        return fetch(API_DROP, {
            method: 'POST',
            headers: { 'Content-Type': 'application/json' },
            body: JSON.stringify({ session_id: mine }),
            credentials: 'include',
            keepalive: true
        }).catch(function () {}).then(function () {
            if (!silent) showSetup();
        });
    }

    // ---- 开一间 ------------------------------------------------------
    function start() {
        var persona = ($('quiet-persona').value || '').trim();
        var btn = $('quiet-start');
        btn.disabled = true;
        $('quiet-note').textContent = '正在开…';
        fetch(API_OPEN, {
            method: 'POST',
            headers: { 'Content-Type': 'application/json' },
            body: JSON.stringify({ persona: persona }),
            credentials: 'include'
        }).then(function (r) { return r.json(); }).then(function (d) {
            btn.disabled = false;
            if (!d || !d.success) {
                $('quiet-note').textContent = (d && d.error) || '开不起来';
                return;
            }
            sid = d.session_id;
            turns = 0;
            $('quiet-note').textContent = '';
            showRoom();
            meta((d.model ? d.model + ' · ' : '') + '整段上下文 · 不落盘 · 关窗即焚');
            if (!d.configured && d.note) append('q-sys', d.note);
        }).catch(function (e) {
            btn.disabled = false;
            $('quiet-note').textContent = '请求失败：' + e.message;
        });
    }

    // ---- 发一句 ------------------------------------------------------
    function send() {
        var input = $('quiet-input');
        var text = (input.value || '').trim();
        if (!text || busy || !sid) return;
        input.value = '';
        append('q-me', text);
        var shell = append('q-ai', '…');
        var body = '';
        busy = true;
        $('quiet-send').style.display = 'none';
        $('quiet-stop').style.display = 'inline-block';
        var thinkNode = null;

        abortCtl = new AbortController();
        fetch(API_SAY, {
            method: 'POST',
            headers: { 'Content-Type': 'application/json' },
            body: JSON.stringify({ session_id: sid, message: text }),
            credentials: 'include',
            signal: abortCtl.signal
        }).then(function (res) {
            if (res.status === 409) throw new Error('这间净室已经结束，重新开一间');
            if (!res.ok) throw new Error('HTTP ' + res.status);
            var reader = res.body.getReader();
            var dec = new TextDecoder();
            var buf = '';
            function pump() {
                return reader.read().then(function (r) {
                    if (r.done) return;
                    buf += dec.decode(r.value, { stream: true });
                    var parts = buf.split('\n\n');
                    buf = parts.pop() || '';
                    parts.forEach(function (part) {
                        if (part.indexOf('data: ') !== 0) return;
                        var data;
                        try { data = JSON.parse(part.slice(6)); } catch (e) { return; }
                        if (data.type === 'thinking') {
                            if (!thinkNode) thinkNode = append('q-think', '🧠 ' + data.content);
                            else thinkNode.textContent = '🧠 ' + data.content;
                        } else if (data.type === 'chunk') {
                            // 状态行只在等回复时有用；正文一开始就撤掉，别留在记录里
                            if (thinkNode && !body) { thinkNode.remove(); thinkNode = null; }
                            body += data.content || '';
                            shell.textContent = body;
                            scrollDown();
                        } else if (data.type === 'error') {
                            shell.className = 'q-msg q-sys';
                            shell.textContent = data.content || '出错了';
                        } else if (data.type === 'done') {
                            if (typeof data.turns === 'number') turns = data.turns;
                        }
                    });
                    return pump();
                });
            }
            return pump();
        }).then(function () {
            if (!body && shell.textContent === '…') shell.textContent = '（空回复）';
            busy = false;
            abortCtl = null;
            $('quiet-send').style.display = 'inline-block';
            $('quiet-stop').style.display = 'none';
            meta('整段上下文 ' + turns + ' 轮 · 只在内存里 · 关窗即焚');
        }).catch(function (e) {
            busy = false;
            abortCtl = null;
            $('quiet-send').style.display = 'inline-block';
            $('quiet-stop').style.display = 'none';
            if (!body) {
                shell.className = 'q-msg q-sys';
                shell.textContent = e && e.name === 'AbortError' ? '（已停止）' : (e.message || '请求失败');
            }
        });
    }

    // ---- 事件绑定 ----------------------------------------------------
    function bind() {
        var startBtn = $('quiet-start');
        if (!startBtn || startBtn.dataset.bound) return;
        startBtn.dataset.bound = '1';

        startBtn.addEventListener('click', start);

        Array.prototype.forEach.call(document.querySelectorAll('#quiet-presets .quiet-chip'), function (chip) {
            chip.addEventListener('click', function () {
                Array.prototype.forEach.call(document.querySelectorAll('#quiet-presets .quiet-chip'), function (c) {
                    c.classList.remove('on');
                });
                chip.classList.add('on');
                $('quiet-persona').value = chip.getAttribute('data-persona') || '';
                $('quiet-persona').focus();
            });
        });

        $('quiet-send').addEventListener('click', send);
        $('quiet-stop').addEventListener('click', function () {
            if (abortCtl) { try { abortCtl.abort(); } catch (e) {} }
        });
        $('quiet-input').addEventListener('keydown', function (e) {
            if (e.key === 'Enter' && !e.shiftKey) { e.preventDefault(); send(); }
        });
        $('quiet-input').addEventListener('input', function () {
            this.style.height = 'auto';
            this.style.height = Math.min(this.scrollHeight, 120) + 'px';
        });

        var burnBtn = document.querySelector('#win-quiet .btn-quiet-burn');
        if (burnBtn) burnBtn.addEventListener('click', function () { burn(false); });

        var closeBtn = document.querySelector('#win-quiet .btn-close');
        if (closeBtn) closeBtn.addEventListener('click', function () { burn(true); });
    }

    // 刷新/关标签页也把那间房删掉：一次性会话不该在内存里等着
    window.addEventListener('pagehide', function () { burn(true); });
    window.addEventListener('beforeunload', function () { burn(true); });

    if (document.readyState === 'loading') {
        document.addEventListener('DOMContentLoaded', bind);
    } else {
        bind();
    }

    window.MrQuiet = {
        onOpen: function () { bind(); },
        reset: function () { burn(false); },
        sessionId: function () { return sid; }
    };
})();
