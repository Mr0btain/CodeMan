// The spike opens this file with --lsp. It has one error and one warning on purpose, so clangd has something to say
#include <string>
#include <vector>

struct Ticket {
    int number = 0;
    std::string title;
};

int total(const std::vector<Ticket>& tickets)
{
    int sum = 0;
    for (const Ticket& ticket : tickets)
        sum += ticket.number;
    int unused = 42;
    return sum + missingFunction();
}

int main()
{
    std::vector<Ticket> tickets{{1042, "Brake pads"}, {1043, "Oil change"}};
    return total(tickets) > 0 ? 0 : 1;
}
