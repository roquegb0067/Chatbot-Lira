#include <arpa/inet.h>
#include <iostream>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

int main() {
    int sock = socket(AF_INET, SOCK_DGRAM, 0);
    if (sock < 0) {
        std::cerr << "Erro ao criar socket\n";
        return 1;
    }

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = INADDR_ANY;
    addr.sin_port = htons(5000);

    if (bind(sock, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) < 0) {
        std::cerr << "Erro no bind na porta 5000\n";
        close(sock);
        return 1;
    }

    std::cout << "Ouvindo UDP na porta 5000...\n";

    char buf[1024];
    while (true) {
        ssize_t n = recvfrom(sock, buf, sizeof(buf) - 1, 0, nullptr, nullptr);
        if (n > 0) {
            buf[n] = '\0';
            std::cout << "Recebido: " << buf << "\n";
        }
    }

    close(sock);
    return 0;
}
