# CSOPESY_MO2

A command-line Multitasking Operating System Emulator developed in C++ that simulates process scheduling, CPU execution, memory management, and demand paging.

## Group Developers

- Austria, Ma. Alexandria
- De Leon, Sofia Ysabela
- Guererro, Laura Mae
- Patricio, Anne Beatriz

## Entry Class / Main Function

- **Entry file:** `main.cpp`

## Program Requirements

The following software and tools are required to build and run the project:

- Visual Studio Code
- MinGW-w64 with GCC and G++
- C++17 or later
- Windows PowerShell or a compatible terminal

## Features

- **Configuration Management** — Loads system parameters from `config.txt`, including CPU count, scheduler type, quantum cycles, process generation frequency, instruction limits, execution delay, and memory allocation settings.

- **Multicore CPU Simulation** — Simulates CPU cores executing processes concurrently using worker threads.

- **Process Scheduling** — Implements Round Robin (RR) scheduling with configurable time quantum and a ready queue for process execution.

- **Process Management** — Simulates process creation, execution, state transitions, and completion. Processes can be monitored through the emulator's commands.

- **Instruction Execution** — Generates and executes simulated process instructions, including variable declaration, memory access, and printing output.

- **Memory Management** — Manages system memory and process memory allocation using configurable memory limits and frame sizes.

- **Demand Paging** — Loads virtual memory pages into physical memory as processes access them. Handles page faults and allocates available frames when needed.

- **Page Replacement** — Uses a page replacement mechanism when physical memory is full, allowing pages to be evicted and stored for later access.

- **Backing Store** — Stores evicted page data in a backing store file named `csopesy-backing-store.txt`, supporting page data preservation and monitoring.

- **System Monitoring** — Provides commands such as `process-smi` and `vmstat` to display process, CPU, memory, frame, and paging information.

- **Command Interface** — Supports emulator commands for initialization, process creation and management, scheduler testing, system monitoring, and process screen access.

## Technologies Used

| Technology | Purpose |
|---|---|
| C++ | Main programming language |
| C++17 | Language standard |
| Multithreading | Simulates concurrent CPU core execution |
| MinGW-w64 / GCC / G++ | Compiler toolchain |
| Windows PowerShell | Command-line interface for running the emulator |

---

## Running the Program via VS Code (Recommended)

### 1. Install Prerequisites
Ensure that Visual Studio Code and the C++ extensions are installed, along with MinGW-w64 and its GCC/G++ compiler toolchain.

### 2. Open the Project
Open the `CSOPESY_MO2` project folder in Visual Studio Code.

### 3. Build the Application
Open the integrated terminal in VS Code and compile the program:

```bash
g++ -std=c++17 -O2 -o main main.cpp -lpthread
```

### 4. Launch the Application
Run the compiled executable:

```powershell
.\main.exe
```

### 5. Initialize the Emulator
Once the program starts, enter:

```text
initialize
```

The emulator will load the configuration and initialize its simulated CPU and memory system.

---

## Emulator Commands

| Command | Description |
|---|---|
| `initialize` | Initializes the emulator using the configuration file |
| `scheduler-test` | Starts automatic process generation and scheduler testing |
| `screen -ls` | Lists active and completed processes with CPU utilization information |
| `screen -s <process>` | Opens a process screen |
| `screen -r <process>` | Resumes or reopens a process screen |
| `process-smi` | Displays process and memory usage information |
| `vmstat` | Displays CPU, memory, frame, and paging statistics |
| `vmstat -f` | Displays detailed frame information |
| `report-util` | Generates a CPU utilization report |
| `exit` | Exits the emulator |

---

## Alternative: Building and Running via Terminal

### 1. Open a Terminal
In VS Code, select **Terminal → New Terminal** and navigate to the project directory.

### 2. Compile the Application

Run:

```bash
g++ -std=c++17 -O2 -o main main.cpp -lpthread
```

### 3. Run the Application

Launch the compiled executable using PowerShell:

```powershell
.\main.exe
```

---

## Project Structure

```text
CSOPESY_MO2/
├── main.cpp
├── config.txt
├── csopesy-backing-store.txt
└── README.md
```

The backing store file is generated or updated by the emulator during paging activity.

---

## Notes

- Ensure `config.txt` is located in the project directory and contains valid configuration values.
- Memory sizes and frame sizes must follow the emulator's supported constraints.
- The backing store file is used to record page data during paging operations.
- CPU utilization and memory statistics depend on process activity and the configured system parameters.
