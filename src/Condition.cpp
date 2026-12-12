#include "Condition.h"

namespace Condition
{
	struct Expression::Node
	{
		enum class Kind
		{
			kTrue,
			kFalse,
			kNot,
			kAnd,
			kOr,
			kLoaded,
			kCrcEqual,
			kCrcNotEqual
		};

		Kind                        kind{ Kind::kTrue };
		std::string                 plugin;
		std::uint32_t               crc{ 0 };
		std::shared_ptr<const Node> left;
		std::shared_ptr<const Node> right;
	};

	namespace
	{
		using Node = Expression::Node;
		using NodePtr = std::shared_ptr<const Node>;

		class Parser
		{
		public:
			explicit Parser(std::string_view a_text) :
				_text(a_text) {}

			NodePtr Run()
			{
				auto node = Or();
				Skip();
				if (node && _pos < _text.size()) {
					Fail(std::format("unexpected '{}'", _text.substr(_pos, 12)));
					return nullptr;
				}
				return node;
			}

			[[nodiscard]] const std::string& Error() const { return _error; }

		private:
			void Skip()
			{
				while (_pos < _text.size() && std::isspace(static_cast<unsigned char>(_text[_pos]))) {
					++_pos;
				}
			}

			bool Take(std::string_view a_token)
			{
				Skip();
				if (_text.substr(_pos).starts_with(a_token)) {
					_pos += a_token.size();
					return true;
				}
				return false;
			}

			// A keyword: the word, not followed by another identifier character.
			bool TakeWord(std::string_view a_word)
			{
				Skip();
				if (!_text.substr(_pos).starts_with(a_word)) {
					return false;
				}
				const auto after = _pos + a_word.size();
				if (after < _text.size() && (std::isalnum(static_cast<unsigned char>(_text[after])) || _text[after] == '_')) {
					return false;
				}
				_pos = after;
				return true;
			}

			NodePtr Fail(std::string a_what)
			{
				if (_error.empty()) {
					_error = std::format("{} at character {}", a_what, _pos + 1);
				}
				return nullptr;
			}

			static NodePtr Make(Node::Kind a_kind, NodePtr a_left = nullptr, NodePtr a_right = nullptr)
			{
				auto node = std::make_shared<Node>();
				node->kind = a_kind;
				node->left = std::move(a_left);
				node->right = std::move(a_right);
				return node;
			}

			NodePtr Or()
			{
				auto left = And();
				while (left && Take("||")) {
					auto right = And();
					if (!right) {
						return nullptr;
					}
					left = Make(Node::Kind::kOr, left, right);
				}
				return left;
			}

			NodePtr And()
			{
				auto left = Unary();
				while (left && Take("&&")) {
					auto right = Unary();
					if (!right) {
						return nullptr;
					}
					left = Make(Node::Kind::kAnd, left, right);
				}
				return left;
			}

			NodePtr Unary()
			{
				Skip();
				if (_pos >= _text.size()) {
					return Fail("expression ends too soon");
				}
				if (Take("!")) {
					auto inner = Unary();
					return inner ? Make(Node::Kind::kNot, inner) : nullptr;
				}
				if (Take("(")) {
					auto inner = Or();
					if (!inner) {
						return nullptr;
					}
					if (!Take(")")) {
						return Fail("missing ')'");
					}
					return inner;
				}
				if (TakeWord("true")) {
					return Make(Node::Kind::kTrue);
				}
				if (TakeWord("false")) {
					return Make(Node::Kind::kFalse);
				}
				if (TakeWord("loaded")) {
					auto name = Argument("loaded");
					if (!name) {
						return nullptr;
					}
					auto node = std::make_shared<Node>();
					node->kind = Node::Kind::kLoaded;
					node->plugin = std::move(*name);
					return node;
				}
				if (TakeWord("crc")) {
					auto name = Argument("crc");
					if (!name) {
						return nullptr;
					}
					Node::Kind kind;
					if (Take("==")) {
						kind = Node::Kind::kCrcEqual;
					} else if (Take("!=")) {
						kind = Node::Kind::kCrcNotEqual;
					} else {
						return Fail("crc(...) must be followed by == or != and a hex value");
					}
					auto value = Hex();
					if (!value) {
						return Fail("expected a CRC (1 to 8 hex digits, 0x optional)");
					}
					auto node = std::make_shared<Node>();
					node->kind = kind;
					node->plugin = std::move(*name);
					node->crc = *value;
					return node;
				}
				return Fail(std::format("expected loaded(...), crc(...), !, ( or true/false, found '{}'", _text.substr(_pos, 12)));
			}

			// ( "name" )
			std::optional<std::string> Argument(std::string_view a_function)
			{
				if (!Take("(")) {
					Fail(std::format("{} needs ( after it", a_function));
					return std::nullopt;
				}
				Skip();
				if (!Take("\"")) {
					Fail(std::format("{}(...) needs a plugin name in double quotes", a_function));
					return std::nullopt;
				}
				const auto end = _text.find('"', _pos);
				if (end == std::string_view::npos) {
					Fail("missing closing \"");
					return std::nullopt;
				}
				std::string name(_text.substr(_pos, end - _pos));
				_pos = end + 1;
				if (name.empty()) {
					Fail("empty plugin name");
					return std::nullopt;
				}
				if (!Take(")")) {
					Fail(std::format("missing ')' after {}(\"...\"", a_function));
					return std::nullopt;
				}
				return name;
			}

			std::optional<std::uint32_t> Hex()
			{
				Skip();
				auto start = _pos;
				if (_text.substr(_pos, 2) == "0x" || _text.substr(_pos, 2) == "0X") {
					start += 2;
				}
				auto end = start;
				while (end < _text.size() && std::isxdigit(static_cast<unsigned char>(_text[end]))) {
					++end;
				}
				const auto digits = end - start;
				if (digits == 0 || digits > 8 || (end < _text.size() && (std::isalnum(static_cast<unsigned char>(_text[end])) || _text[end] == '_'))) {
					return std::nullopt;
				}
				std::uint32_t value = 0;
				std::from_chars(_text.data() + start, _text.data() + end, value, 16);
				_pos = end;
				return value;
			}

			std::string_view _text;
			std::size_t      _pos{ 0 };
			std::string      _error;
		};

		bool Eval(const Node& a_node, const Environment& a_env)
		{
			switch (a_node.kind) {
			case Node::Kind::kTrue:
				return true;
			case Node::Kind::kFalse:
				return false;
			case Node::Kind::kNot:
				return !Eval(*a_node.left, a_env);
			case Node::Kind::kAnd:
				return Eval(*a_node.left, a_env) && Eval(*a_node.right, a_env);
			case Node::Kind::kOr:
				return Eval(*a_node.left, a_env) || Eval(*a_node.right, a_env);
			case Node::Kind::kLoaded:
				return a_env.loaded && a_env.loaded(a_node.plugin);
			case Node::Kind::kCrcEqual:
			case Node::Kind::kCrcNotEqual:
				{
					// No file = no CRC: "== x" is false and "!= x" is true.
					const auto crc = a_env.crc ? a_env.crc(a_node.plugin) : std::nullopt;
					const bool same = crc && *crc == a_node.crc;
					return a_node.kind == Node::Kind::kCrcEqual ? same : !same;
				}
			}
			return false;
		}

		void CollectCrc(const Node& a_node, std::vector<std::string>& a_out)
		{
			if (a_node.kind == Node::Kind::kCrcEqual || a_node.kind == Node::Kind::kCrcNotEqual) {
				a_out.push_back(a_node.plugin);
			}
			if (a_node.left) {
				CollectCrc(*a_node.left, a_out);
			}
			if (a_node.right) {
				CollectCrc(*a_node.right, a_out);
			}
		}
	}

	Expression Expression::Parse(std::string_view a_text)
	{
		Expression expression;
		const bool blank = std::ranges::all_of(a_text, [](char c) { return std::isspace(static_cast<unsigned char>(c)); });
		if (blank) {
			auto node = std::make_shared<Node>();
			node->kind = Node::Kind::kTrue;
			expression._root = node;
			return expression;
		}
		Parser parser(a_text);
		expression._root = parser.Run();
		if (!expression._root) {
			expression._error = parser.Error().empty() ? "invalid expression" : parser.Error();
		}
		return expression;
	}

	bool Expression::Evaluate(const Environment& a_env) const
	{
		return _root && Eval(*_root, a_env);
	}

	std::vector<std::string> Expression::CrcPlugins() const
	{
		std::vector<std::string> out;
		if (_root) {
			CollectCrc(*_root, out);
		}
		return out;
	}
}
