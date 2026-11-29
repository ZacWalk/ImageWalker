// ImageWalker by Zac Walker
// The IW_TEST harness of iw/testrunner.h for the modern imaging suite on Linux, where that Win32 harness does not
// build: cases run in source order, and the process returns the number of failed cases.

#pragma once

#include <cstdarg>
#include <cstdio>
#include <exception>

namespace IW::Test
{
	struct Case
	{
		const char* name;
		void (*run)();
		Case* next;
	};

	namespace Detail
	{
		inline Case*& Head()
		{
			static Case* head = nullptr;
			return head;
		}

		inline int& CaseFailures()
		{
			static int failures = 0;
			return failures;
		}

		inline int& Checks()
		{
			static int checks = 0;
			return checks;
		}

		inline void Print(const char* format, ...) __attribute__((format(printf, 1, 2)));

		inline void Print(const char* format, ...)
		{
			va_list args;
			va_start(args, format);
			std::vprintf(format, args);
			va_end(args);
			std::fflush(stdout);
		}
	}

	struct Registrar
	{
		explicit Registrar(Case& item)
		{
			item.next = Detail::Head();
			Detail::Head() = &item;
		}
	};

	inline void Fail(const char* expression, const char* file, const int line)
	{
		++Detail::CaseFailures();
		Detail::Print("\n    FAIL %s(%d): %s", file, line, expression);
	}

	// Runs every registered case and returns the number that failed, or 1 when none is registered.
	inline int RunAll(const char* appName)
	{
		Detail::CaseFailures() = 0;
		Detail::Checks() = 0;
		Detail::Print("%s tests\n", appName);

		// Registration reverses source order; run them the way they were written.
		Case* ordered = nullptr;
		for (Case* item = Detail::Head(); item != nullptr;)
		{
			Case* next = item->next;
			item->next = ordered;
			ordered = item;
			item = next;
		}
		Detail::Head() = ordered;

		int total = 0;
		int failed = 0;
		for (Case* item = ordered; item != nullptr; item = item->next)
		{
			++total;
			const int before = Detail::CaseFailures();
			Detail::Print("  %-48s", item->name);
			try
			{
				item->run();
			}
			catch (const std::exception& error)
			{
				Fail(error.what(), item->name, 0);
			}
			catch (...)
			{
				Fail("unhandled exception", item->name, 0);
			}
			if (Detail::CaseFailures() == before) Detail::Print(" ok\n");
			else
			{
				Detail::Print("\n  %-48s FAILED\n", item->name);
				++failed;
			}
		}

		Detail::Print("%d of %d passed, %d checks, %d assertion failures\n", total - failed, total, Detail::Checks(),
		              Detail::CaseFailures());
		return total > 0 ? failed : 1;
	}
}

// The argument names the test's function, which a declaration cannot parenthesise.
// NOLINTBEGIN(bugprone-macro-parentheses)
#define IW_TEST(iw_test_name)                                                                                          \
	static void iw_test_name();                                                                                        \
	static ::IW::Test::Case iw_test_case_##iw_test_name = {#iw_test_name, &iw_test_name, nullptr};                     \
	static ::IW::Test::Registrar iw_test_reg_##iw_test_name(iw_test_case_##iw_test_name);                              \
	static void iw_test_name()
// NOLINTEND(bugprone-macro-parentheses)

#define IW_CHECK(iw_expr)                                                                                              \
	do                                                                                                                 \
	{                                                                                                                  \
		++::IW::Test::Detail::Checks();                                                                                \
		if (!(iw_expr)) ::IW::Test::Fail(#iw_expr, __FILE__, __LINE__);                                                \
	} while (0)

#define IW_CHECK_EQ(iw_a, iw_b)                                                                                        \
	do                                                                                                                 \
	{                                                                                                                  \
		++::IW::Test::Detail::Checks();                                                                                \
		if (!((iw_a) == (iw_b))) ::IW::Test::Fail(#iw_a " == " #iw_b, __FILE__, __LINE__);                             \
	} while (0)
