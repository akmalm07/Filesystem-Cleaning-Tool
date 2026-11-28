#pragma once

#include <memory>
#include <string_view>
#include <vector>

namespace clean
{
	class Command
	{
	public:
		virtual ~Command() = default;
		virtual void execute(const std::vector<std::string_view>& options) = 0;
	};

	class HelpCommand : public Command
	{
	public:
		void execute(const std::vector<std::string_view>& options) override;
	};

	class VersionCommand : public Command
	{
	public:
		void execute(const std::vector<std::string_view>& options) override;
	};

	class ListenCommand : public Command
	{
	public:
		void execute(const std::vector<std::string_view>& options) override;
	};

	class ExecuteCommand : public Command
	{
	public:
		void execute(const std::vector<std::string_view>& options) override;
	};

	class SortCommand : public Command
	{
	public:
		void execute(const std::vector<std::string_view>& options) override;

	private:
		void print_sort_help() const;
		void print_sort_example() const;
	};

	std::unique_ptr<Command> create_command(std::string_view command);
	void print_help();
}
