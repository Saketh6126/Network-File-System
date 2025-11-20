# Network Deployment Guide

This guide explains how to deploy the Distributed File System across multiple physical devices on a network.

## Overview

The system consists of three components that can run on different machines:
- **Name Server** - Central coordinator (one instance)
- **Storage Servers** - File storage nodes (multiple instances)
- **Clients** - User interface (multiple instances)

## Quick Start

### Scenario: 3 Machines on Same Network

Assume the following setup:
- **Machine A** (192.168.1.100) - Name Server
- **Machine B** (192.168.1.101) - Storage Server 1
- **Machine C** (192.168.1.102) - Storage Server 2 + Client

#### On Machine A (Name Server):

```bash
# Compile
make

# Start Name Server on default port 8080
./name_server

# Or custom port
./name_server 9090
```

**Output:**
```
=== Name Server Starting ===
  Port: 8080
============================

[Thu Nov 20 17:00:00 2025] [INFO] Name Server listening on port 8080
```

#### On Machine B (Storage Server 1):

```bash
# Compile
make

# Connect to Name Server at 192.168.1.100
./storage_server 9001 192.168.1.100

# Or with custom Name Server port
./storage_server 9001 192.168.1.100 9090
```

**Output:**
```
=== Storage Server Configuration ===
  Port:        9001
  Name Server: 192.168.1.100:8080
=====================================

[Thu Nov 20 17:00:05 2025] [INFO] Connected to Name Server, registering port 9001
[Thu Nov 20 17:00:05 2025] [INFO] Storage Server listening on port 9001
```

#### On Machine C (Storage Server 2):

```bash
./storage_server 9002 192.168.1.100
```

#### On Machine C (Client):

```bash
# Connect to Name Server at 192.168.1.100
./client 192.168.1.100

# Or with custom port
./client 192.168.1.100 9090
```

**Output:**
```
Connecting to Name Server at 192.168.1.100:8080
[Thu Nov 20 17:00:10 2025] [INFO] Connected to Name Server.
Enter username:
```

## Environment Variables (Alternative)

Instead of passing IP addresses as command-line arguments, you can use environment variables:

### On Storage Server Machines:

```bash
export NM_IP=192.168.1.100
export NM_PORT=8080
./storage_server 9001
```

### On Client Machines:

```bash
export NM_IP=192.168.1.100
export NM_PORT=8080
./client
```

## Command-Line Reference

### Name Server

```
Usage: ./name_server [PORT]

Arguments:
  PORT  Port number to listen on (default: 8080)

Environment Variables:
  NM_PORT  Name Server port

Examples:
  ./name_server           # Default port 8080
  ./name_server 9090      # Custom port 9090
  NM_PORT=9090 ./name_server  # Using environment variable
```

### Storage Server

```
Usage: ./storage_server <PORT> [NAME_SERVER_IP] [NAME_SERVER_PORT]

Arguments:
  PORT              Port number for this storage server (required)
  NAME_SERVER_IP    IP address of Name Server (default: 127.0.0.1)
  NAME_SERVER_PORT  Port of Name Server (default: 8080)

Environment Variables:
  NM_IP    Name Server IP address
  NM_PORT  Name Server port

Examples:
  ./storage_server 9000                        # Localhost Name Server
  ./storage_server 9000 192.168.1.100          # Remote Name Server
  ./storage_server 9000 192.168.1.100 9090     # Custom NM port
  NM_IP=192.168.1.100 ./storage_server 9000    # Environment variable
```

### Client

```
Usage: ./client [NAME_SERVER_IP] [NAME_SERVER_PORT]

Arguments:
  NAME_SERVER_IP    IP address of Name Server (default: 127.0.0.1)
  NAME_SERVER_PORT  Port of Name Server (default: 8080)

Environment Variables:
  NM_IP    Name Server IP address
  NM_PORT  Name Server port

Examples:
  ./client                           # Localhost Name Server
  ./client 192.168.1.100             # Remote Name Server
  ./client 192.168.1.100 9090        # Custom NM port
  NM_IP=192.168.1.100 ./client       # Environment variable
```

## Network Configuration

### Finding Your IP Address

**On Linux:**
```bash
ip addr show
# or
hostname -I
```

**On macOS:**
```bash
ifconfig | grep "inet " | grep -v 127.0.0.1
```

**On Windows:**
```cmd
ipconfig
```

Look for addresses starting with:
- `192.168.x.x` (typical home network)
- `10.x.x.x` (typical enterprise network)
- `172.16.x.x` to `172.31.x.x` (enterprise network)

### Firewall Configuration

Ensure the required ports are open on each machine:

#### Name Server Machine

**Ports to open:**
- 8080 (or custom port) - TCP incoming

**Linux (ufw):**
```bash
sudo ufw allow 8080/tcp
sudo ufw status
```

**Linux (firewalld):**
```bash
sudo firewall-cmd --permanent --add-port=8080/tcp
sudo firewall-cmd --reload
```

**macOS:**
```bash
# System Settings > Network > Firewall > Options
# Add ./name_server to allowed applications
```

#### Storage Server Machines

**Ports to open:**
- 9001, 9002, etc. - TCP incoming (for clients)
- 8080 - TCP outgoing (to Name Server)

**Linux (ufw):**
```bash
sudo ufw allow 9001/tcp
sudo ufw allow 9002/tcp
```

#### Client Machines

**Ports to open:**
- 8080 - TCP outgoing (to Name Server)
- 9001, 9002, etc. - TCP outgoing (to Storage Servers)

Usually no firewall configuration needed for outgoing connections.

### Port Forwarding (If Using Router)

If the Name Server is behind a router and you want to access it from outside your local network:

1. Log in to your router's admin page
2. Find Port Forwarding settings
3. Forward external port 8080 to internal IP:port (e.g., 192.168.1.100:8080)
4. Use your public IP address when connecting from external networks

## Testing Network Connectivity

### Test Name Server Connectivity

From any machine:
```bash
# Check if Name Server port is accessible
nc -zv 192.168.1.100 8080
# or
telnet 192.168.1.100 8080
```

### Test Storage Server Connectivity

```bash
nc -zv 192.168.1.101 9001
```

### Troubleshooting Connection Issues

**If "Connection refused":**
1. Check if the server is running
2. Verify the IP address and port
3. Check firewall settings
4. Ensure machines are on the same network

**If "No route to host":**
1. Verify network connectivity: `ping 192.168.1.100`
2. Check if machines are on same subnet
3. Verify router/switch configuration

**If "Name or service not known":**
1. Verify IP address format
2. Don't use hostnames unless DNS is configured
3. Use numeric IP addresses (e.g., 192.168.1.100)

## Deployment Topologies

### Topology 1: All on Same Machine (Development)

```
Machine A (localhost)
├── Name Server (Port 8080)
├── Storage Server 1 (Port 9001)
├── Storage Server 2 (Port 9002)
└── Client

Commands:
  Terminal 1: ./name_server
  Terminal 2: ./storage_server 9001
  Terminal 3: ./storage_server 9002
  Terminal 4: ./client
```

### Topology 2: Distributed (Small Network)

```
Machine A (192.168.1.100)    Machine B (192.168.1.101)    Machine C (192.168.1.102)
└── Name Server              ├── Storage Server 1         ├── Storage Server 2
                             └── Client                   └── Client

Commands:
  Machine A: ./name_server
  Machine B: ./storage_server 9001 192.168.1.100
             ./client 192.168.1.100
  Machine C: ./storage_server 9002 192.168.1.100
             ./client 192.168.1.100
```

### Topology 3: Cloud Deployment

```
Cloud Server (public-ip: 203.0.113.50)
└── Name Server (Port 8080)

Local Machine 1                 Local Machine 2
├── Storage Server 1            ├── Storage Server 2
└── Client                      └── Client

Commands:
  Cloud:     ./name_server
  Machine 1: ./storage_server 9001 203.0.113.50
             ./client 203.0.113.50
  Machine 2: ./storage_server 9002 203.0.113.50
             ./client 203.0.113.50
```

## Security Considerations

⚠️ **Warning:** This system does not include encryption or authentication beyond basic username/password.

For production use:
1. Use a VPN or SSH tunnel for communication
2. Implement TLS/SSL encryption
3. Add certificate-based authentication
4. Use strong firewall rules
5. Monitor logs for suspicious activity

### SSH Tunnel Example (Secure Connection)

If connecting over untrusted network:

```bash
# On client machine, create SSH tunnel to Name Server
ssh -L 8080:localhost:8080 user@192.168.1.100

# In another terminal, connect through tunnel
./client localhost 8080
```

## Performance Optimization

### Network Latency

- **Same Subnet**: < 1ms latency, excellent performance
- **Same Building**: 1-5ms latency, good performance
- **Same City**: 5-20ms latency, acceptable
- **Long Distance**: > 50ms latency, may have noticeable delays

### Bandwidth Considerations

- Minimum: 1 Mbps per client (text files)
- Recommended: 10 Mbps per client
- For large files: 100 Mbps+ recommended

## Example: University Lab Deployment

Deploy across computer lab with 10 machines:

**Lab Computer 1** (192.168.100.1):
```bash
./name_server
```

**Lab Computers 2-5** (192.168.100.2 - 192.168.100.5):
```bash
# Each runs a storage server
./storage_server 9001 192.168.100.1  # Machine 2
./storage_server 9002 192.168.100.1  # Machine 3
./storage_server 9003 192.168.100.1  # Machine 4
./storage_server 9004 192.168.100.1  # Machine 5
```

**Lab Computers 6-10** (192.168.100.6 - 192.168.100.10):
```bash
# Students run clients
./client 192.168.100.1
```

This provides:
- 1 Name Server
- 4 Storage Servers (high availability)
- 5 Concurrent clients

## Monitoring

### Check Active Connections

**On Name Server machine:**
```bash
netstat -an | grep 8080
# or
lsof -i :8080
```

**On Storage Server machine:**
```bash
netstat -an | grep 9001
```

### View System Logs

All components log to stderr with timestamps:
```bash
# Redirect to file
./name_server 2> name_server.log

# View logs
tail -f name_server.log
```

## FAQ

**Q: Can I run multiple Name Servers?**  
A: No, the system requires exactly one Name Server as the central coordinator.

**Q: How many Storage Servers can I run?**  
A: Unlimited. Each Storage Server runs on a unique port.

**Q: Can clients connect from different networks?**  
A: Yes, if the Name Server is accessible (public IP or port forwarding).

**Q: What happens if the Name Server goes down?**  
A: All operations will fail. Consider implementing high availability for production.

**Q: Can I mix local and remote Storage Servers?**  
A: Yes, some can be on localhost while others are remote.

**Q: Do all machines need to compile the code?**  
A: Yes, currently each machine needs the binary for its component. Alternatively, copy the compiled binaries.

## Support

For issues:
1. Check logs for error messages
2. Verify network connectivity (ping, nc, telnet)
3. Ensure correct IP addresses and ports
4. Check firewall settings
5. Refer to README.md for feature documentation
