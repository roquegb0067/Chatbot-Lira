#include <algorithm>    // std::clamp, std::max (limitar valores e pegar o maior)
#include <arpa/inet.h>    // htons, ntohs (conversão de porta para ordem de rede)
#include <cmath>        // std::fabs, std::isfinite (valor absoluto e checagem de NaN/infinito)
#include <cstring>      // std::memcpy (cópia segura de bytes brutos)
#include <iomanip>      // std::fixed, std::setprecision (formatação de casas decimais)
#include <iostream>     // std::cout, std::cerr (entrada/saída padrão no terminal)
#include <netinet/in.h> // sockaddr_in, INADDR_ANY (endereços IPv4)
#include <string>       // std::string (texto dinâmico)
#include <sys/socket.h> // socket, bind, recvfrom, AF_INET, SOCK_DGRAM (API UDP POSIX)
#include <unistd.h>     // close (fechar descritor de arquivo/socket)

namespace ui { // Agrupa constantes e funções visuais do terminal
constexpr const char* RESET   = "\033[0m";        // Reseta cor e estilo para o padrão
constexpr const char* BOLD    = "\033[1m";        // Ativa negrito
constexpr const char* CIANO   = "\033[36m";       // Cor ciano para bordas/título
constexpr const char* VERDE   = "\033[1;34m";       // Cor verde para volume baixo/médio
constexpr const char* AMARELO = "\033[33m";       // Cor amarela para volume alto
constexpr const char* VERM    = "\033[31m";       // Cor vermelha para pico/erros
constexpr const char* CINZA   = "\033[90m";       // Cor cinza para vazio e rodapé
constexpr const char* LIMPAR  = "\033[2J\033[H";  // Limpa a tela e joga o cursor pro topo (1,1)

std::string barra_volume(float vol, int largura = 30) { // Monta a barra colorida de volume
    float v = std::clamp(vol, 0.0f, 1.0f);             // Garante volume entre 0.0 e 1.0
    int preenchidos = static_cast<int>(v *2* largura);   // Quantos caracteres "#" ficam acesos

    std::string bar;                                   // String que acumula a barra ANSI
    for (int i = 0; i < largura; ++i) {                // Percorre cada coluna da barra
        if (i < preenchidos) {                         // Coluna ativa (tem áudio)
            if (i < largura * 6 / 10)      bar += std::string(VERDE) + "#";   // Até 60%: verde
            else if (i < largura * 85 / 100) bar += std::string(AMARELO) + "#"; // 60%–85%: amarelo
            else                             bar += std::string(VERM) + "#";    // Acima de 85%: vermelho
        } else {                                       // Coluna vazia
            bar += std::string(CINZA) + ".";           // Ponto cinza de fundo
        }
    }
    bar += RESET;                                      // Fecha o código ANSI no fim da barra
    return bar;                                        // Devolve a barra pronta pra imprimir
}
} // namespace ui

int main() { // Ponto de entrada do programa
    int sock = socket(AF_INET, SOCK_DGRAM, 0); // Cria socket IPv4 (AF_INET) UDP (SOCK_DGRAM)
    if (sock < 0) { // Falha ao abrir o socket no SO
        std::cerr << ui::VERM << "[ERRO] Falha ao criar socket UDP\n" << ui::RESET; // Loga erro
        return 1; // Encerra com código de erro
    }

    sockaddr_in addr{}; // Zera a struct de endereço IPv4
    addr.sin_family = AF_INET; // Define família IPv4
    addr.sin_addr.s_addr = INADDR_ANY; // Aceita pacotes em qualquer interface local
    addr.sin_port = htons(5000); // Define porta 5000 em network byte order

    if (bind(sock, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) < 0) { // Reserva a porta 5000
        std::cerr << ui::VERM << "[ERRO] Falha no bind na porta 5000\n" << ui::RESET; // Loga erro
        close(sock); // Libera o socket antes de sair
        return 1; // Encerra com erro
    }

    unsigned long pacotes = 0; // Contador total de datagramas válidos recebidos
    float pico = 0.0f; // Maior volume recente (com decaimento)
    float ultimo_vol = 0.0f; // Último volume RMS recebido do Python
    std::string status = "AGUARDANDO AUDIO (GEMINI LIVE)"; // Estado atual exibido no HUD

    while (true) { // Loop contínuo de monitoramento
        char buf[1024]; // Buffer temporário para o pacote UDP
        ssize_t n = recvfrom(sock, buf, sizeof(buf) - 1, 0, nullptr, nullptr); // Bloqueia até chegar pacote

        if (n >= static_cast<ssize_t>(sizeof(float))) { // Confere se veio pelo menos 1 float (4 bytes)
            float volume = 0.0f; // Variável de destino do float
            std::memcpy(&volume, buf, sizeof(float)); // Copia bytes crus sem violar strict aliasing

            if (!std::isfinite(volume)) { // Evita NaN ou infinito corromper o HUD
                volume = 0.0f;
            }
            volume = std::clamp(std::fabs(volume), 0.0f, 1.0f); // Normaliza para [0.0, 1.0]

            ++pacotes; // Incrementa contagem de pacotes
            ultimo_vol = volume; // Atualiza volume atual
            pico = std::max(pico * 0.985f, volume); // Aplica decaimento suave no pico
            status = (volume > 0.02f) ? "FALANDO" : "SILENCIO"; // Classifica fala vs silêncio
        } else if (n > 0) { // Chegou dado, mas menor que um float
            status = "PACOTE CURTO/INVALIDO"; // Avisa no HUD
        }

        std::cout << ui::LIMPAR // Redesenha o monitor no mesmo lugar da tela
                  << ui::CIANO << ui::BOLD // Estilo do banner
                  << "+======================================================+\n"
                  << "|        GEMINI LIVE AUDIO MONITOR  [UDP :5000]        |\n"
                  << "+======================================================+"
                  << ui::RESET << "\n"
                  << "  Status  : " << ui::BOLD << status << ui::RESET << "\n" // Linha de status
                  << "  Volume  : [" << ui::barra_volume(ultimo_vol, 30) << "] " // Barra gráfica
                  << std::fixed << std::setprecision(3) << ultimo_vol << "\n" // Valor numérico
                  << "  Pico    : " << std::fixed << std::setprecision(3) << pico << "\n" // Pico atual
                  << "  Pacotes : " << pacotes << "\n" // Total de pacotes
                  << ui::CINZA << "  Ctrl+C para encerrar | Fonte: 127.0.0.1 (Python)" // Rodapé
                  << ui::RESET << "\n"
                  << std::flush; // Força saída imediata no Termux
    }

    close(sock); // Fecha o socket (alcançado se sair do loop)
    return 0; // Saída normal
}
