# miniapisound

Servidor HTTP minimalista em C para **enviar** e **tocar** arquivos de áudio na máquina onde o processo está rodando. Útil para automações, scripts e dispositivos na rede local que precisam disparar um som sem instalar uma stack pesada.

Funciona em **Linux** e **Windows**.

## Requisitos

### Compilação

- **GCC** ou **Clang** (e `make`)
- **Linux:** bibliotecas padrão do sistema
- **Windows:** MinGW ou MSVC com Winsock (`ws2_32`)

### Reprodução de áudio

O servidor dispara o player em segundo plano. Pelo menos um destes deve estar no `PATH` (Linux) ou instalado (caminhos fixos no Linux: `/usr/bin/mpv`, etc.):

| Player   | Linux | Windows |
|----------|-------|---------|
| `mpv`    | sim   | sim     |
| `mpg123` | sim   | sim     |
| `ffplay` | sim   | sim     |

No **Linux**, a saída usa **PulseAudio**. É possível fixar o dispositivo com a variável `PULSE_SINK`. Sem ela, o servidor tenta escolher um sink de saída (evita loopback/microfone).

## Compilar e executar

```bash
make
./server [porta] [diretório_de_mídia]
```

| Argumento | Padrão | Descrição |
|-----------|--------|-----------|
| `porta` | `8080` | Porta TCP de escuta (`0.0.0.0`) |
| `diretório_de_mídia` | `.` | Pasta onde os áudios são salvos e de onde são lidos para `/play` |

Atalho do Makefile:

```bash
make run    # equivalente a: ./server 8080 .
```

**Windows:**

```bash
make
server.exe 8080 C:\caminho\para\audios
```

## Endpoints

### `GET /` e `GET /health`

Health check. Resposta: `200` com corpo `ok`.

### `GET /upload`

Página HTML (pt-BR) com formulário para envio de arquivo (`multipart/form-data`).

### `POST /upload`

Envia um áudio para o diretório de mídia.

**Multipart (navegador ou `curl -F`):**

```bash
curl -X POST http://localhost:8080/upload -F "file=@musica.mp3"
```

**Corpo bruto** com nome na query:

```bash
curl -X POST "http://localhost:8080/upload?file=musica.mp3" \
  --data-binary @musica.mp3
```

Extensões aceitas: `.mp3`, `.wav`, `.ogg`, `.flac`, `.m4a`, `.aac`, `.opus`.  
Tamanho máximo do upload: **64 MiB**. Nomes de arquivo não podem conter `..`, barras ou caracteres inseguros.

### `GET /play`

Toca um arquivo já salvo no diretório de mídia.

| Query | Obrigatório | Descrição |
|-------|-------------|-----------|
| `file` | sim | Nome do arquivo (apenas basename, sem caminhos) |
| `volume` | não | Inteiro `0`–`100` |

```bash
curl "http://localhost:8080/play?file=musica.mp3"
curl "http://localhost:8080/play?file=musica.mp3&volume=50"
```

Resposta em texto plano com confirmação, sink (Linux) e volume.

## Exemplo de fluxo

```bash
make
./server 8080 ./sounds

# Enviar
curl -X POST http://127.0.0.1:8080/upload -F "file=@alerta.mp3"

# Tocar
curl "http://127.0.0.1:8080/play?file=alerta.mp3&volume=80"
```

Ou abra `http://localhost:8080/upload` no navegador.

## Limpeza

```bash
make clean
```

## Licença

Não definida neste repositório — defina conforme o uso do projeto.