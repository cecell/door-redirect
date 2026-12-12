#pragma once

// A rule's "when" expression, e.g.
//   loaded("Open Cities Skyrim.esp") && !loaded("Foo.esp") && crc("Bar.esp") == 0x1A2B3C4D
//   (loaded("A.esp") || loaded("B.esp")) && !(loaded("C.esp"))
//
// Grammar (whitespace anywhere between tokens):
//   expr    := and ( "||" and )*
//   and     := unary ( "&&" unary )*
//   unary   := "!" unary | "(" expr ")" | "true" | "false" | call
//   call    := "loaded" "(" string ")"
//            | "crc" "(" string ")" ( "==" | "!=" ) hex     hex = 1-8 hex digits, 0x optional
//   string  := '"' any characters except '"' '"'
// Plugin names compare without case. && binds tighter than ||.
namespace Condition
{
	// What the game (or a unit test) answers.
	struct Environment
	{
		std::function<bool(std::string_view)>                         loaded;  // plugin active in the load order
		std::function<std::optional<std::uint32_t>(std::string_view)> crc;     // file CRC-32, nullopt if no file
	};

	class Expression
	{
	public:
		// Empty text = always true. On a syntax error, error() says what and where.
		static Expression Parse(std::string_view a_text);

		[[nodiscard]] bool               ok() const { return _error.empty(); }
		[[nodiscard]] const std::string& error() const { return _error; }

		// A failed parse evaluates to false.
		[[nodiscard]] bool Evaluate(const Environment& a_env) const;

		// Every plugin named by crc(...), so the caller can compute only those.
		[[nodiscard]] std::vector<std::string> CrcPlugins() const;

		struct Node;

	private:
		std::shared_ptr<const Node> _root;
		std::string                 _error;
	};
}
