# Deep I2C Web Scanner

Ferramenta de diagnóstico I2C para ESP32, implementada com ESP-IDF. O ESP32
cria um ponto de acesso Wi-Fi e disponibiliza uma interface web para executar
varreduras manuais do barramento.

## Funcionalidades

- varredura dos endereços I2C de 7 bits entre `0x01` e `0x7E`;
- uso dos pinos padrão do ESP32 (`SDA=GPIO21` e `SCL=GPIO22`);
- seleção opcional de GPIOs personalizados para SDA e SCL;
- recriação do barramento I2C a cada varredura;
- pull-ups internos habilitados durante a inicialização do barramento;
- leitura de dois bytes a partir do registrador `0x00` de cada dispositivo;
- apresentação do endereço e dos valores dos registradores `0x00` e `0x01` em
  uma tabela;
- execução da varredura somente por solicitação do usuário na interface web.

O scanner não tenta identificar automaticamente o modelo do dispositivo. Os
valores lidos devem ser interpretados de acordo com o datasheet do componente.
Alguns dispositivos podem responder ao endereço, mas não aceitar a leitura
sequencial iniciada em `0x00`; nesses casos, a tabela informa que os dois bytes
não foram devolvidos.

## Interface

Após a inicialização, conecte-se ao ponto de acesso criado pelo ESP32:

| Parâmetro | Valor |
|---|---|
| SSID | `PCB-TESTE` |
| Senha | `teste-pcb` |
| Endereço | `http://192.168.4.1` |

Com a opção de pinos personalizados desmarcada, o scanner utiliza GPIO21 e
GPIO22. Ao ativá-la, a interface habilita os campos SDA e SCL.

GPIO6 a GPIO11 são rejeitados porque normalmente estão reservados para a flash
do módulo ESP32. SDA e SCL devem ser GPIOs diferentes e capazes de operar como
saída.

## Estrutura

```text
.
├── CMakeLists.txt
├── sdkconfig.defaults
├── main
│   ├── CMakeLists.txt
│   ├── idf_component.yml
│   ├── main.c
│   └── web
│       └── index.html
└── scripts
    └── validate-web.mjs
```

O arquivo HTML é incorporado ao firmware durante a compilação. O componente
`espressif/cjson` é gerenciado pelo ESP-IDF Component Manager.

## Requisitos

- ESP32;
- ESP-IDF 6.0.2;
- Python e ferramentas instaladas pelo ESP-IDF;
- Node.js somente para executar a validação opcional da interface.

## Compilação

Em um terminal com o ambiente ESP-IDF carregado:

```powershell
idf.py set-target esp32
idf.py build
```

Para gravar e abrir o monitor serial:

```powershell
idf.py -p COM4 flash monitor
```

Substitua `COM4` pela porta associada ao dispositivo.

## Uso com outras variantes do ESP32

O projeto está configurado atualmente para o target `esp32` e usa como padrão
`SDA=GPIO21` e `SCL=GPIO22`. Esses valores não são detectados automaticamente
pelo ESP-IDF: eles estão definidos em `main/main.c`:

```c
#define DEFAULT_SDA_GPIO GPIO_NUM_21
#define DEFAULT_SCL_GPIO GPIO_NUM_22
```

Ao portar a ferramenta para outra variante da família ESP32, é necessário:

1. consultar o pinout e o esquema da placa de desenvolvimento utilizada;
2. escolher GPIOs disponíveis e capazes de operar como saída;
3. alterar `DEFAULT_SDA_GPIO` e `DEFAULT_SCL_GPIO` em `main/main.c`;
4. revisar `is_flash_gpio()`, pois os GPIOs reservados para flash ou PSRAM
   dependem do chip, do módulo e da placa;
5. selecionar o target correspondente e fazer uma compilação limpa.

Por exemplo, algumas placas ESP32-S3 usam GPIO8 como SDA e GPIO9 como SCL. Para
uma placa com esse roteamento, as definições poderiam ser alteradas para:

```c
#define DEFAULT_SDA_GPIO GPIO_NUM_8
#define DEFAULT_SCL_GPIO GPIO_NUM_9
```

Em seguida, o projeto deve ser recompilado para o target correto:

```powershell
idf.py fullclean
idf.py set-target esp32s3
idf.py build
```

GPIO8 e GPIO9 são apenas um exemplo comum em algumas placas ESP32-S3, não um
padrão universal do chip. Se a placa usar outros pinos, devem prevalecer o
esquema elétrico e o pinout do fabricante.

Essas alterações são necessárias porque o ESP-IDF configura a matriz de GPIO
com os números fornecidos pela aplicação; ele não possui uma associação
universal de SDA e SCL para todas as placas. O binário também é específico para
o target selecionado e não deve ser reutilizado entre variantes diferentes do
ESP32.

## Validação da interface

```powershell
node scripts/validate-web.mjs
```

## Limitações

- a ferramenta opera como mestre I2C em 100 kHz;
- o scan não identifica protocolos diferentes de I2C;
- os registradores `0x00` e `0x01` não têm o mesmo significado em todos os
  dispositivos;
- pull-ups externos adequados continuam recomendados para operação confiável;
- a interface não altera registradores nem controla saídas dos dispositivos.
