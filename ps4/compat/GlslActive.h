// SPDX-FileCopyrightText: 2026 Forja SX2
// SPDX-License-Identifier: GPL-3.0+

#pragma once

// Forja SX2 (638 in the app, "Efectos en una pasada", AI-assisted): of a shader's text, the part its #if leave in. tfx.glsl is 57 KB with
// comments and every effect of the PS2, and one effect uses about 6 of them: glslang went over all of it for each new effect, twice.
//
// It only takes out what can't change the result: comments, blank lines and the blocks whose #if says no. Every #define of a kept block
// stays, and glslang does the rest. Only conditions of whole numbers, defined() and the text's own macros are worked out; anything else
// (an unknown name, a macro with arguments in a condition, a stray #endif) gives the text back as it came.

#include <cstdlib>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

class ForjaGlslActive
{
public:
	static std::string Get(std::string_view source)
	{
		ForjaGlslActive self;
		std::string out;
		return self.Run(source, out) ? out : std::string(source);
	}

private:
	struct Token
	{
		char kind; // 'n' number, 'i' name, 'o' operator
		long long number;
		std::string text;
	};
	struct Block
	{
		bool parent; // what surrounds it is in
		bool taken; // one of its parts was already in
		bool in;
		bool had_else;
	};

	std::unordered_map<std::string, std::string> m_macros;
	std::unordered_map<std::string, bool> m_with_arguments;
	std::vector<Token> m_tokens;
	size_t m_at = 0;
	bool m_unknown = false;

	static bool IsName(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' || (c >= '0' && c <= '9'); }

	static std::string WithoutComments(std::string_view s)
	{
		std::string out;
		out.reserve(s.size());
		for (size_t i = 0; i < s.size();)
		{
			if (s[i] == '/' && i + 1 < s.size() && s[i + 1] == '/')
			{
				while (i < s.size() && s[i] != '\n')
					i++;
			}
			else if (s[i] == '/' && i + 1 < s.size() && s[i + 1] == '*')
			{
				const size_t end = s.find("*/", i + 2);
				i = (end == std::string_view::npos) ? s.size() : end + 2;
				out += ' ';
			}
			else if (s[i] == '\r')
				i++;
			else
				out += s[i++];
		}
		return out;
	}

	bool Tokenize(std::string_view s, std::vector<Token>& out, int depth)
	{
		if (depth > 16)
			return false;
		for (size_t i = 0; i < s.size();)
		{
			const char c = s[i];
			if (c == ' ' || c == '\t')
				i++;
			else if (c >= '0' && c <= '9')
			{
				size_t e = i;
				while (e < s.size() && IsName(s[e]))
					e++;
				std::string number(s.substr(i, e - i));
				if (number.back() == 'u' || number.back() == 'U')
					number.pop_back();
				char* end = nullptr;
				const long long value = std::strtoll(number.c_str(), &end, 0);
				if (number.empty() || *end != 0)
					return false;
				out.push_back({'n', value, {}});
				i = e;
			}
			else if (IsName(c))
			{
				size_t e = i;
				while (e < s.size() && IsName(s[e]))
					e++;
				std::string name(s.substr(i, e - i));
				i = e;
				if (name == "defined")
				{
					while (i < s.size() && (s[i] == ' ' || s[i] == '\t'))
						i++;
					const bool paren = i < s.size() && s[i] == '(';
					if (paren)
						i++;
					while (i < s.size() && (s[i] == ' ' || s[i] == '\t'))
						i++;
					e = i;
					while (e < s.size() && IsName(s[e]))
						e++;
					const std::string what(s.substr(i, e - i));
					i = e;
					if (what.empty() || IsReserved(what))
						return false;
					if (paren)
					{
						while (i < s.size() && (s[i] == ' ' || s[i] == '\t'))
							i++;
						if (i >= s.size() || s[i++] != ')')
							return false;
					}
					out.push_back({'n', IsDefined(what) ? 1 : 0, {}});
					continue;
				}
				const auto it = m_macros.find(name);
				if (it == m_macros.end() || !Tokenize(it->second, out, depth + 1))
					return false; // not a macro of the text (or one with arguments)
			}
			else
			{
				static constexpr std::string_view two[] = {"||", "&&", "==", "!=", "<=", ">=", "<<", ">>"};
				std::string op(1, c);
				for (const std::string_view t : two)
				{
					if (s.substr(i, 2) == t)
						op = t;
				}
				if (op.size() == 1 && std::string_view("()!~+-*/%<>&^|").find(c) == std::string_view::npos)
					return false;
				i += op.size();
				out.push_back({'o', 0, std::move(op)});
			}
		}
		return true;
	}

	static bool IsReserved(const std::string& name) { return name.rfind("GL_", 0) == 0 || name.rfind("__", 0) == 0 || name == "VULKAN"; }
	bool IsDefined(const std::string& name) const { return m_macros.count(name) != 0 || m_with_arguments.count(name) != 0; }

	bool Is(std::string_view op) const { return m_at < m_tokens.size() && m_tokens[m_at].kind == 'o' && m_tokens[m_at].text == op; }

	long long Unary()
	{
		if (m_at >= m_tokens.size())
		{
			m_unknown = true;
			return 0;
		}
		if (m_tokens[m_at].kind == 'n')
			return m_tokens[m_at++].number;
		const std::string op = m_tokens[m_at++].text;
		if (op == "!")
			return !Unary();
		if (op == "~")
			return ~Unary();
		if (op == "-")
			return -Unary();
		if (op == "+")
			return Unary();
		if (op == "(")
		{
			const long long value = Binary(0);
			if (!Is(")"))
				m_unknown = true;
			m_at++;
			return value;
		}
		m_unknown = true;
		return 0;
	}

	static int Level(const std::string& op)
	{
		static const std::unordered_map<std::string, int> levels = {{"||", 1}, {"&&", 2}, {"|", 3}, {"^", 4}, {"&", 5}, {"==", 6}, {"!=", 6}, {"<", 7},
			{">", 7}, {"<=", 7}, {">=", 7}, {"<<", 8}, {">>", 8}, {"+", 9}, {"-", 9}, {"*", 10}, {"/", 10}, {"%", 10}};
		const auto it = levels.find(op);
		return it == levels.end() ? 0 : it->second;
	}

	long long Binary(int level)
	{
		long long a = Unary();
		while (!m_unknown && m_at < m_tokens.size() && m_tokens[m_at].kind == 'o')
		{
			const std::string op = m_tokens[m_at].text;
			const int mine = Level(op);
			if (mine == 0 || mine <= level)
				break;
			m_at++;
			const long long b = Binary(mine);
			if ((op == "/" || op == "%") && b == 0)
			{
				m_unknown = true;
				return 0;
			}
			a = op == "||" ? (a || b) : op == "&&" ? (a && b) : op == "|" ? (a | b) : op == "^" ? (a ^ b) : op == "&" ? (a & b) :
				op == "==" ? (a == b) : op == "!=" ? (a != b) : op == "<" ? (a < b) : op == ">" ? (a > b) : op == "<=" ? (a <= b) :
				op == ">=" ? (a >= b) : op == "<<" ? (a << (b & 31)) : op == ">>" ? (a >> (b & 31)) : op == "+" ? (a + b) :
				op == "-" ? (a - b) : op == "*" ? (a * b) : op == "/" ? (a / b) : (a % b);
		}
		return a;
	}

	// Whether the condition holds; m_unknown when it can't be told.
	bool Condition(std::string_view text)
	{
		m_tokens.clear();
		m_at = 0;
		if (!Tokenize(text, m_tokens, 0) || m_tokens.empty())
		{
			m_unknown = true;
			return false;
		}
		const long long value = Binary(0);
		if (m_at != m_tokens.size())
			m_unknown = true;
		return value != 0;
	}

	static std::string_view Trim(std::string_view s)
	{
		while (!s.empty() && (s.front() == ' ' || s.front() == '\t'))
			s.remove_prefix(1);
		while (!s.empty() && (s.back() == ' ' || s.back() == '\t'))
			s.remove_suffix(1);
		return s;
	}

	bool Run(std::string_view source, std::string& out)
	{
		if (source.find("\\\n") != std::string_view::npos || source.find("\\\r") != std::string_view::npos)
			return false; // lines that go on in the next one
		const std::string text = WithoutComments(source);
		out.reserve(source.size() / 4);
		std::vector<Block> blocks;
		bool in = true;
		for (size_t start = 0; start < text.size();)
		{
			size_t end = text.find('\n', start);
			if (end == std::string::npos)
				end = text.size();
			const std::string_view line = Trim(std::string_view(text).substr(start, end - start));
			start = end + 1;
			if (line.empty())
				continue;
			if (line[0] != '#')
			{
				if (in)
				{
					out.append(line);
					out += '\n';
				}
				continue;
			}
			std::string_view rest = Trim(line.substr(1));
			size_t n = 0;
			while (n < rest.size() && IsName(rest[n]))
				n++;
			const std::string_view what = rest.substr(0, n);
			rest = Trim(rest.substr(n));
			if (what == "if" || what == "ifdef" || what == "ifndef")
			{
				bool yes = false;
				if (in)
				{
					if (what == "if")
						yes = Condition(rest);
					else
					{
						const std::string name(rest);
						if (name.empty() || IsReserved(name))
							return false;
						yes = IsDefined(name) == (what == "ifdef");
					}
					if (m_unknown)
						return false;
				}
				blocks.push_back({in, yes, in && yes, false});
				in = blocks.back().in;
				continue;
			}
			if (what == "elif" || what == "else")
			{
				if (blocks.empty() || blocks.back().had_else)
					return false;
				Block& block = blocks.back();
				bool yes = false;
				if (block.parent && !block.taken)
				{
					yes = what == "else" || Condition(rest);
					if (m_unknown)
						return false;
				}
				block.had_else = what == "else";
				block.taken |= yes;
				block.in = block.parent && yes;
				in = block.in;
				continue;
			}
			if (what == "endif")
			{
				if (blocks.empty())
					return false;
				in = blocks.back().parent;
				blocks.pop_back();
				continue;
			}
			if (!in)
				continue;
			if (what == "define" || what == "undef")
			{
				n = 0;
				while (n < rest.size() && IsName(rest[n]))
					n++;
				const std::string name(rest.substr(0, n));
				if (name.empty())
					return false;
				m_macros.erase(name);
				m_with_arguments.erase(name);
				if (what == "define")
				{
					if (n < rest.size() && rest[n] == '(')
						m_with_arguments[name] = true;
					else
						m_macros[name] = std::string(Trim(rest.substr(n)));
				}
			}
			out.append(line);
			out += '\n';
		}
		return blocks.empty();
	}
};
