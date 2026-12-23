	struct Json
	{
		enum Kind { Null, Boolean, Number, String, Array, Object } kind = Null;
		bool boolean = false;
		double number = 0.0;
		std::string text;
		std::string key; // object member name; stored on child nodes to keep recursion well-formed
		std::vector<Json> array;
		std::vector<Json> object;

		const Json* Get(const char* memberName) const
		{
			if (kind != Object || !memberName) return nullptr;
			for (const auto& entry : object) if (entry.key == memberName) return &entry;
			return nullptr;
		}
		double Num(double fallback = 0.0) const { return kind == Number ? number : fallback; }
		bool AsBool(bool fallback = false) const { return kind == Boolean ? boolean : fallback; }
		std::string Str(const char* fallback = "") const { return kind == String ? text : std::string(fallback); }
	};

	class JsonParser
	{
	public:
		explicit JsonParser(const char* data) : cursor(data) {}
		bool Parse(Json& out) { Skip(); return Value(out, 0); }
		bool ParseDocument(Json& out)
		{
			if (!Parse(out)) return false;
			Skip();
			return *cursor == '\0';
		}
	private:
		const char* cursor = nullptr;

		void Skip()
		{
			while (cursor && (*cursor == ' ' || *cursor == '\t' || *cursor == '\r' || *cursor == '\n')) ++cursor;
		}
		bool Literal(const char* word)
		{
			const size_t length = strlen(word);
			if (!cursor || strncmp(cursor, word, length) != 0) return false;
			cursor += length;
			return true;
		}
		bool Value(Json& out, int depth)
		{
			if (!cursor || depth > 48) return false;
			Skip();
			if (*cursor == '{') return Object(out, depth);
			if (*cursor == '[') return Array(out, depth);
			if (*cursor == '"') { out.kind = Json::String; return String(out.text); }
			if (Literal("true")) { out.kind = Json::Boolean; out.boolean = true; return true; }
			if (Literal("false")) { out.kind = Json::Boolean; out.boolean = false; return true; }
			if (Literal("null")) { out.kind = Json::Null; return true; }
			return Number(out);
		}
		bool String(std::string& out)
		{
			if (!cursor || *cursor != '"') return false;
			++cursor;
			out.clear();
			while (cursor && *cursor && *cursor != '"')
			{
				const char c = *cursor++;
				if (c != '\\') { out += c; continue; }
				const char escape = *cursor ? *cursor++ : '\0';
				switch (escape)
				{
				case '"': out += '"'; break;
				case '\\': out += '\\'; break;
				case '/': out += '/'; break;
				case 'b': out += '\b'; break;
				case 'f': out += '\f'; break;
				case 'n': out += '\n'; break;
				case 'r': out += '\r'; break;
				case 't': out += '\t'; break;
				case 'u':
				{
					unsigned code = 0;
					for (int i = 0; i < 4 && cursor && isxdigit(static_cast<unsigned char>(*cursor)); ++i)
					{
						const char digit = *cursor++;
						code = code * 16 + (digit <= '9' ? digit - '0' : (digit | 0x20) - 'a' + 10);
					}
					if (code < 0x80) out += static_cast<char>(code);
					else if (code < 0x800)
					{
						out += static_cast<char>(0xC0 | (code >> 6));
						out += static_cast<char>(0x80 | (code & 0x3F));
					}
					else
					{
						out += static_cast<char>(0xE0 | (code >> 12));
						out += static_cast<char>(0x80 | ((code >> 6) & 0x3F));
						out += static_cast<char>(0x80 | (code & 0x3F));
					}
					break;
				}
				default: break;
				}
			}
			if (cursor && *cursor == '"') { ++cursor; return true; }
			return false;
		}
		bool Number(Json& out)
		{
			char* end = nullptr;
			const double value = strtod(cursor, &end);
			if (end == cursor) return false;
			cursor = end;
			out.kind = Json::Number;
			out.number = value;
			return true;
		}
		bool Array(Json& out, int depth)
		{
			out.kind = Json::Array;
			++cursor;
			Skip();
			if (cursor && *cursor == ']') { ++cursor; return true; }
			while (cursor)
			{
				Json item;
				if (!Value(item, depth + 1)) return false;
				out.array.push_back(std::move(item));
				Skip();
				if (cursor && *cursor == ',') { ++cursor; continue; }
				if (cursor && *cursor == ']') { ++cursor; return true; }
				return false;
			}
			return false;
		}
		bool Object(Json& out, int depth)
		{
			out.kind = Json::Object;
			++cursor;
			Skip();
			if (cursor && *cursor == '}') { ++cursor; return true; }
			while (cursor)
			{
				Skip();
				std::string key;
				if (!String(key)) return false;
				Skip();
				if (!cursor || *cursor != ':') return false;
				++cursor;
				Json value;
				if (!Value(value, depth + 1)) return false;
				value.key = std::move(key);
				out.object.emplace_back(std::move(value));
				Skip();
				if (cursor && *cursor == ',') { ++cursor; continue; }
				if (cursor && *cursor == '}') { ++cursor; return true; }
				return false;
			}
			return false;
		}
	};

	bool ParseJson(const std::string& text, Json& out)
	{
		if (text.find('\0') != std::string::npos) return false;
		const size_t start = text.compare(0, 3, "\xEF\xBB\xBF") == 0 ? 3 : 0;
		JsonParser parser(text.c_str() + start);
		Json parsed;
		if (!parser.ParseDocument(parsed)) return false;
		out = std::move(parsed);
		return true;
	}

