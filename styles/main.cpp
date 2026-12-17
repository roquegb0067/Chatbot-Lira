// socket UDP simples
int sock = socket(AF_INET, SOCK_DGRAM, 0);
bind(sock, ... 5000 ...);

while(true) {
    float volume;
    recv(sock, &volume, sizeof(volume), 0);
    // volume vem de 0.0 a 1.0
    int barras = volume * 30;
    // desenha com FTXUI / ncurses / até cout mesmo
    std::cout << "\r[" << std::string(barras, '#') << std::string(30-barras, ' ') << "]" << std::flush;
}