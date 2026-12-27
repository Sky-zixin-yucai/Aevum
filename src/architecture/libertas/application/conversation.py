"""本地对话处理。"""

from __future__ import annotations

import time
from typing import Dict, List

from libertas.application import agent_loop, cloud_chat
from libertas.application.chat_memory import ChatHistory
from libertas.application.components import ApplicationComponents
from libertas.application.state import ApplicationState
from libertas.foundation.terminal import terminal


class ConversationService:
    """执行安全检查、记忆读写，并把自由文本交给云端模型。

    有可用密钥时回复来自模型；没有或调用失败时退回本地规则，并把原因
    附在回复末尾——不静默换成念稿，否则用户会以为模型在用。
    """

    def __init__(self, components: ApplicationComponents, state: ApplicationState, data_dir: str = ""):
        self.components = components
        self.state = state
        self.data_dir = data_dir
        # 当前激活的身份档案（/api/auth/subusers 里 active 那条）由运行时注入；
        # 没有激活项时返回 None。
        self.identity_provider = None
        # 人格设置里那些开关（思考过程等）的读取口，同样由运行时注入。
        self.prompt_provider = None
        # 最近一轮的模型推理（来自 <thinking> 段或 reasoning_content），
        # 对话流把它作为「思考过程」发给前端；规则回复时为空。
        self.last_thinking = ""
        # 对话历史：内存态由中继持有，落盘是 jsonl，两条路读回逐字一致。
        self.history = ChatHistory(data_dir or "")

    def respond(self, user_input: str, user_id: str = "anonymous") -> str:
        text = self._normalize(user_input)
        self.state.active_user = user_id
        self.last_thinking = ""
        started = time.time()

        security = self._security_check(text)
        if not security.get("通过", True):
            reasons = "；".join(security.get("风险原因", [])) or "输入未通过安全检查"
            return f"请求未处理。原因: {reasons}"

        self._remember(text, user_id, owner=user_id)
        reply, source_note = self._answer(text, user_id)
        reply = self._post_process(reply, text)
        if source_note:
            reply = reply + "\n\n（" + source_note + "）"
        self._remember(reply, "assistant", memory_type="对话回复", owner=user_id)
        self.state.record_dialogue()

        elapsed_ms = (time.time() - started) * 1000
        terminal.debug(f"对话处理完成，耗时 {elapsed_ms:.1f} ms", "conversation")
        return reply

    def _normalize(self, value: str) -> str:
        if isinstance(value, bytes):
            return value.decode("utf-8", errors="replace").strip()
        return str(value).strip()

    def _security_check(self, text: str) -> Dict:
        guardian = self.components.guardian
        if guardian is None:
            return {"通过": True}
        try:
            return guardian.check_dialogue_security(text)
        except Exception as exc:
            terminal.warn(f"安全检查不可用: {exc}", "conversation")
            return {"通过": True}

    def _remember(self, content: str, source: str, memory_type: str = "对话",
                  owner: str = "") -> None:
        memory = self.components.memory
        if memory is None or not content:
            return
        try:
            memory.record_memory(
                content=content,
                memory_type=memory_type,
                context={"source": source, "owner": owner},
                context_description=source,
                owner=owner,
            )
        except Exception as exc:
            terminal.warn(f"记忆写入失败: {exc}", "conversation")

    def _related_memories(self, query: str, limit: int = 3, owner: str = None) -> List[str]:
        memory = self.components.memory
        if memory is None:
            return []
        try:
            results = memory.retrieve_mixed(query, quantity=limit, owner=owner) or []
        except TypeError:
            # 老实现不认 owner：宁可少给上下文，也不把别人的东西带进来
            try:
                results = memory.retrieve_mixed(query, quantity=limit) or []
                results = [item for item in results
                           if str(item.get("owner") or "") == str(owner or "")]
            except Exception:
                return []
        except Exception:
            return []
        snippets = []
        # 早期规则模式的旧回复会把模型带偏（它照着说"我跑在规则模式上"），
        # 这类状态描述不当参考，直接跳过。
        stale_marks = ("本地规则模式", "模型接口尚未配置", "配置模型接口后")
        for item in results:
            content = item.get("内容") or item.get("content") or item.get("full_content") or ""
            if not content:
                continue
            text = str(content)
            if any(mark in text for mark in stale_marks):
                continue
            snippets.append(text[:80])
        return snippets

    def _answer(self, text: str, user_id: str = ""):
        """返回 (回复, 来源说明或空)。"""
        related = self._related_memories(text, owner=user_id or None)
        identity = None
        if self.identity_provider is not None:
            try:
                identity = self.identity_provider(user_id)
            except TypeError:
                # 旧签名不接受 user_id：退回无参调用，但至少不会串到别人身上
                try:
                    identity = self.identity_provider()
                except Exception as exc:
                    terminal.warn(f"读取身份档案失败: {exc}", "conversation")
            except Exception as exc:
                terminal.warn(f"读取身份档案失败: {exc}", "conversation")
        system_prompt = cloud_chat.load_persona_prompt(self.data_dir, identity=identity)
        # 记忆里存着早期「本地规则模式」时期的回复，直接当上下文喂给模型，
        # 模型会照着旧记录说「我跑在规则模式上」——用户看到的就成了"还是没接模型"。
        # 这里只让它别复述旧话，不说自己现在跑在哪里：那属于内部实现，说出去没意义。
        system_prompt += (
            "\n下面的历史片段里如果出现「跑在规则上」「接口还没配」之类的旧话，"
            "那是过去的事，不要当现状复述。"
        )
        # AI 的角色收窄成"写调度语句"：执行、装了什么、命令怎么拼都不归它管，
        # 也不告诉它——它只认能力名。这样它既不会假装执行过，也不必知道工具箱里有什么。
        system_prompt += (
            "\n工具调度：你自己不能执行命令、不能访问网络，也不要假装执行过。"
            "你能做的是写调度语句，一行一条，格式是「能力名 目标」，本机会执行、本人会点确认。"
            "可用能力只有这几个："
            "dns <域名>；sniff <主机:端口>；headers <网址>；cert <域名>；"
            "ports <主机>；paths <网址>。全部只读。"
            "一次可以给几行，写完说一句「这些由你来点执行」。"
            "不要写具体命令、不要提工具的名字、不要猜本机装了什么；"
            "目标只能从对方这句话里出现的名字取：这句话里没写目标，就回一句「要查哪个」，"
            "不许从历史记录里挑一个顶上。目标里不要带 http:// 或 https:// 这类协议前缀，"
            "走哪个协议由本机自己试。"
            "认不出的能力不要硬编，直接说这个做不到。"
            "如果他要的是「我这台机器/这个站有什么问题」，一句话「瞄准 <域名或IP> 体检一下」就够了。"
            "这类检查只用于他自己的资产，别对别人的目标给出同样的建议。"
        )
        # 思考过程开关在人格设置里。关掉之后不再要求模型吐思考段，直接回答，
        # 也省掉那一段输出；开着就照旧。
        thinking_on = True
        if self.prompt_provider is not None:
            try:
                thinking_on = bool((self.prompt_provider() or {}).get("thinking_enabled", True))
            except Exception:
                thinking_on = True
        if thinking_on:
            system_prompt += cloud_chat.THINKING_INSTRUCTION
        # 能力卡：名字、参数、一个例子。只给名字模型照样把 paths 写成裸域名。
        system_prompt += "\n\n" + agent_loop.TOOL_CARD
        # 记忆片段不进 system：它每轮都变，塞进固定前缀会把缓存从中间劈开。
        # 放在历史之后、当前问题之前，每轮只有尾部一段是新的。
        memory_block = ""
        if related:
            memory_block = "可参考的用户历史记录（片段）：\n" + "\n".join("  - " + item for item in related)

        session = user_id or "anonymous"
        history = self.history.load(session)
        messages = [{"role": "system", "content": system_prompt}]
        messages.extend(history)
        if memory_block:
            messages.append({"role": "system", "content": memory_block})
        messages.append({"role": "user", "content": text})

        def _chat(msgs, timeout=40.0):
            return cloud_chat.chat_history(msgs, timeout=int(timeout), quiet=False)

        def _execute(lines):
            # 六个能力是本机 socket/urllib 操作，不依赖 HTTP 上下文；headers 与
            # ports 走的是工具库，所以先把装配好的库交给路由层，再以 None 请求调用。
            from libertas.network.http_service.routes import tools as tools_route

            tools_route.set_default_library(getattr(self.components, "tools", None))
            return tools_route._dispatch_sync(None, None, lines)

        result = agent_loop.run_agent(messages, _chat, _execute)
        if result.get("ok"):
            self.last_thinking = str(result.get("thinking") or "").strip()
            reply = str(result.get("text") or "").strip()
            if reply:
                # 历史只收实际发出去的那两段：user 原文、模型原文。
                # 存处理后的正文会让下一轮的 assistant 消息与模型上次输出不一致，
                # 前缀就在那一条断开。
                self.history.append(session, "user", text)
                self.history.append(session, "assistant", str(result.get("raw") or reply))
                # 联网查过就把出处摊在回复末尾：正文里的 [编号] 要靠它才能对上，
                # 不给清单等于让他只能信我。没有来源就不加这段。
                sources = result.get("sources") or []
                if sources:
                    lines = ["", "来源（本机现查，%s）：" % time.strftime("%H:%M")]
                    for index, item in enumerate(sources, 1):
                        lines.append("[%d] %s — %s" % (index, item.get("title") or "", item.get("url") or ""))
                    reply = reply + "\n".join(lines)
                return reply, ""
            return (self._rule_reply(text) or "云端返回了空回复。"), "云端没有给出内容，上面这条来自本地规则"

        rule = self._rule_reply(text)
        reason = str(result.get("error") or "云端调用失败")
        if rule:
            return rule, "以上来自本地规则；" + reason
        return "这条需要模型回答，但云端没有给出回复。", reason

    def _rule_reply(self, text: str) -> str:
        lower = text.lower()
        if any(word in text for word in ("你好", "您好", "嗨", "在吗")) or lower in ("hi", "hello"):
            return "你好。我是 Libertas，本地系统已启动。有什么需要处理的？"
        if any(word in text for word in ("谢谢", "感谢", "多谢")):
            return "不用客气。"
        if any(word in text for word in ("再见", "拜拜", "晚安")) or lower in ("bye", "goodbye"):
            return "再见。"
        if any(word in text for word in ("你是谁", "你叫什么", "介绍一下你自己")):
            return "我是 Libertas，本地桌面系统里的助手，可读写记忆、调用已注册工具并执行安全检查。"
        if any(word in text for word in ("帮助", "怎么用", "能做什么")):
            return "输入 /帮助 查看命令。直接输入文字会先经过安全检查，再写入记忆，然后交给云端模型回答。"
        if any(word in text for word in ("状态", "运行情况")) or lower == "status":
            return "输入 /状态 查看组件可用性与运行计数。"
        if "?" in text or "？" in text or any(word in text for word in ("什么", "怎么", "为什么", "如何")):
            related = self._related_memories(text)
            if related:
                return "相关记忆:\n" + "\n".join(f"  - {item}" for item in related)
            return None
        return None

    def _post_process(self, reply: str, prompt: str) -> str:
        output = self.components.output
        if output is None:
            return reply
        try:
            result = output.process(reply, prompt=prompt)
            return result.content
        except Exception as exc:
            terminal.warn(f"输出处理失败: {exc}", "conversation")
            return reply
