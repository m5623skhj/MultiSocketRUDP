#include <gtest/gtest.h>

#include <WinSock2.h>
#include <WS2tcpip.h>
#include <Windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <future>
#include <iostream>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include "../Logger/Logger.h"
#include "../Common/etc/CoreConstants.h"
#include "../Common/TLS/TLSHelper.h"
#include "../ContentsServer/PacketIdType.h"
#include "../ContentsServer/Protocol.h"
#include "../MultiSocketRUDPServer/LogExtension.h"
#include "../MultiSocketRUDPServer/MultiSocketRUDPCore.h"
#include "../MultiSocketRUDPServer/PacketHandlerUtil.h"
#include "../MultiSocketRUDPServer/RUDPSession.h"
#include "../CoreTest/MultiSocketRUDPCoreTestAccess.h"
#include "../CoreTest/RUDPSessionTestAccess.h"

namespace
{
	using namespace std::chrono_literals;

	constexpr wchar_t TEST_CERT_FILE_NAME[] = L"TestCert.pfx";
	constexpr wchar_t TEST_CERT_PASSWORD[] = L"MultiSocketRUDPIntegrationTest!";

	std::wstring GetRootRelativePath(const wchar_t* relativePath)
	{
		std::array<wchar_t, MAX_PATH> modulePath{};
		GetModuleFileNameW(nullptr, modulePath.data(), static_cast<DWORD>(modulePath.size()));

		std::filesystem::path rootDir = std::filesystem::path(modulePath.data()).parent_path();
		rootDir = rootDir.parent_path();
		rootDir = rootDir.parent_path();

		return (rootDir / relativePath).wstring();
	}

	std::wstring GetTestOptionPath(const wchar_t* relativePath)
	{
		return GetRootRelativePath((std::wstring(L"IntegrationTest\\") + relativePath).c_str());
	}

	std::wstring GetTestCertificatePath()
	{
		return GetTestOptionPath(TEST_CERT_FILE_NAME);
	}

	std::filesystem::path GetTempOptionDirectory()
	{
		return std::filesystem::temp_directory_path() / L"MultiSocketRUDPIntegrationTest";
	}

	bool WriteUtf16TextFile(const std::filesystem::path& filePath, const std::wstring& contents)
	{
		std::error_code errorCode;
		std::filesystem::create_directories(filePath.parent_path(), errorCode);
		if (errorCode)
		{
			return false;
		}

		std::ofstream stream(filePath, std::ios::binary | std::ios::trunc);
		if (not stream.is_open())
		{
			return false;
		}

		constexpr wchar_t utf16Bom = 0xFEFF;
		stream.write(reinterpret_cast<const char*>(&utf16Bom), sizeof(utf16Bom));
		stream.write(reinterpret_cast<const char*>(contents.data()), static_cast<std::streamsize>(contents.size() * sizeof(wchar_t)));
		return stream.good();
	}

	unsigned short AcquireAvailableTcpPort()
	{
		const SOCKET tempSocket = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
		if (tempSocket == INVALID_SOCKET)
		{
			return 0;
		}

		sockaddr_in address{};
		address.sin_family = AF_INET;
		address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
		address.sin_port = 0;

		if (bind(tempSocket, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == SOCKET_ERROR)
		{
			closesocket(tempSocket);
			return 0;
		}

		int addressLength = sizeof(address);
		if (getsockname(tempSocket, reinterpret_cast<sockaddr*>(&address), &addressLength) == SOCKET_ERROR)
		{
			closesocket(tempSocket);
			return 0;
		}

		const unsigned short port = ntohs(address.sin_port);
		closesocket(tempSocket);
		return port;
	}

	bool HasTestCertificateFile()
	{
		std::error_code errorCode;
		return std::filesystem::exists(GetTestCertificatePath(), errorCode) && not errorCode;
	}

	struct TestOptionFiles
	{
		unsigned short brokerPort{};
		std::filesystem::path sessionBrokerOptionPath{};
		std::filesystem::path clientSessionGetterOptionPath{};
	};

	std::optional<TestOptionFiles> CreateTestOptionFiles()
	{
		const unsigned short brokerPort = AcquireAvailableTcpPort();
		if (brokerPort == 0)
		{
			return std::nullopt;
		}

		static std::atomic_uint32_t nextFileId{ 1 };
		const uint32_t fileId = nextFileId.fetch_add(1, std::memory_order_relaxed);
		const auto tempDirectory = GetTempOptionDirectory();

		TestOptionFiles optionFiles;
		optionFiles.brokerPort = brokerPort;
		optionFiles.sessionBrokerOptionPath = tempDirectory / (L"SessionBrokerOption_" + std::to_wstring(fileId) + L".txt");
		optionFiles.clientSessionGetterOptionPath = tempDirectory / (L"ClientSessionGetterOption_" + std::to_wstring(fileId) + L".txt");

		const std::wstring sessionBrokerContents =
			L":SESSION_BROKER\n"
			L"{\n"
			L"\tCORE_IP = \"127.0.0.1\"\n"
			L"\tSESSION_BROKER_PORT = " + std::to_wstring(brokerPort) + L"\n"
			L"}\n";

		const std::wstring clientSessionGetterContents =
			L":SESSION_BROKER\n"
			L"{\n"
			L"\tIP = \"127.0.0.1\"\n"
			L"\tPORT = " + std::to_wstring(brokerPort) + L"\n"
			L"}\n"
			L"\n"
			L":SERIALIZEBUF\n"
			L"{\n"
			L"\tPACKET_CODE\t= 119\n"
			L"\tPACKET_KEY\t= 50\n"
			L"}\n";

		if (not WriteUtf16TextFile(optionFiles.sessionBrokerOptionPath, sessionBrokerContents) ||
			not WriteUtf16TextFile(optionFiles.clientSessionGetterOptionPath, clientSessionGetterContents))
		{
			return std::nullopt;
		}

		return optionFiles;
	}

	struct SessionStats
	{
		std::atomic_int connectedCount{ 0 };
		std::atomic_int disconnectedCount{ 0 };
		std::atomic_int releasedCount{ 0 };
		std::atomic_int pingRequestCount{ 0 };
		std::atomic_int echoRequestCount{ 0 };
		std::atomic_int orderedRequestCount{ 0 };
		std::mutex connectedSessionIdsMutex;
		std::vector<SessionIdType> connectedSessionIds;
		std::mutex lastEchoMutex;
		std::string lastEchoRequest{};

		void Reset()
		{
			connectedCount.store(0, std::memory_order_relaxed);
			disconnectedCount.store(0, std::memory_order_relaxed);
			releasedCount.store(0, std::memory_order_relaxed);
			pingRequestCount.store(0, std::memory_order_relaxed);
			echoRequestCount.store(0, std::memory_order_relaxed);
			orderedRequestCount.store(0, std::memory_order_relaxed);
			{
				std::scoped_lock lock(connectedSessionIdsMutex);
				connectedSessionIds.clear();
			}
			std::scoped_lock lock(lastEchoMutex);
			lastEchoRequest.clear();
		}
	};

	SessionStats& GetSessionStats()
	{
		static SessionStats stats;
		return stats;
	}

	void RegisterContentsPacketsOnce()
	{
		static std::once_flag once;
		std::call_once(once, []
		{
			PacketHandlerUtil::RegisterPacket<Ping>();
			PacketHandlerUtil::RegisterPacket<TestStringPacketReq>();
			PacketHandlerUtil::RegisterPacket<TestPacketReq>();
		});
	}

	class IntegrationSession final : public RUDPSession
	{
	public:
		explicit IntegrationSession(MultiSocketRUDPCore& inCore)
			: RUDPSession(inCore)
		{
			RegisterPacketHandler<IntegrationSession, Ping>(
				static_cast<PacketId>(PACKET_ID::PING),
				&IntegrationSession::OnPing
			);
			RegisterPacketHandler<IntegrationSession, TestStringPacketReq>(
				static_cast<PacketId>(PACKET_ID::TEST_STRING_PACKET_REQ),
				&IntegrationSession::OnTestStringPacketReq
			);
			RegisterPacketHandler<IntegrationSession, TestPacketReq>(
				static_cast<PacketId>(PACKET_ID::TEST_PACKET_REQ),
				&IntegrationSession::OnTestPacketReq
			);
		}

	private:
		void OnConnected() override
		{
			GetSessionStats().connectedCount.fetch_add(1, std::memory_order_relaxed);
			std::scoped_lock lock(GetSessionStats().connectedSessionIdsMutex);
			GetSessionStats().connectedSessionIds.emplace_back(GetSessionId());
		}

		void OnDisconnected() override
		{
			GetSessionStats().disconnectedCount.fetch_add(1, std::memory_order_relaxed);
		}

		void OnReleased() override
		{
			GetSessionStats().releasedCount.fetch_add(1, std::memory_order_relaxed);
		}

		void OnPing(const Ping&)
		{
			GetSessionStats().pingRequestCount.fetch_add(1, std::memory_order_relaxed);
			Pong pong;
			EXPECT_TRUE(SendPacket(pong));
		}

		void OnTestStringPacketReq(const TestStringPacketReq& packet)
		{
			GetSessionStats().echoRequestCount.fetch_add(1, std::memory_order_relaxed);
			{
				std::scoped_lock lock(GetSessionStats().lastEchoMutex);
				GetSessionStats().lastEchoRequest = packet.testString;
			}

			TestStringPacketRes response;
			response.echoString = packet.testString;
			if (packet.testString.starts_with("unreliable:"))
			{
				EXPECT_TRUE(SendUnreliablePacket(response));
			}
			else
			{
				EXPECT_TRUE(SendPacket(response));
			}
		}

		void OnTestPacketReq(const TestPacketReq& packet)
		{
			GetSessionStats().orderedRequestCount.fetch_add(1, std::memory_order_relaxed);
			TestPacketRes response;
			response.order = packet.order;
			EXPECT_TRUE(SendPacket(response));
		}
	};

	class IntegrationServerHarness
	{
	public:
		explicit IntegrationServerHarness(std::wstring inSessionBrokerOptionPath)
			: serverCore(TLSHelper::ServerCertificateConfig::FromPfxFile(GetTestCertificatePath(), TEST_CERT_PASSWORD))
			, sessionBrokerOptionPath(std::move(inSessionBrokerOptionPath))
		{
		}

		bool Start()
		{
			RegisterContentsPacketsOnce();
			auto factory = [](MultiSocketRUDPCore& inCore) -> RUDPSession*
			{
				return new IntegrationSession(inCore);
			};

			return serverCore.StartServer(
				GetTestOptionPath(L"TestOptions\\CoreOption.txt"),
				sessionBrokerOptionPath,
				std::move(factory),
				false
			);
		}

		void Stop()
		{
			serverCore.StopServer();
		}

		RUDPSession* ReserveSession()
		{
			return MultiSocketRUDPCoreTestAccess::ReserveSession(serverCore);
		}

		[[nodiscard]]
		unsigned short GetConnectedSessionCount() const
		{
			return serverCore.GetNowSessionCount();
		}

		[[nodiscard]]
		unsigned short GetUnusedSessionCount() const
		{
			return serverCore.GetUnusedSessionCount();
		}

		[[nodiscard]]
		unsigned int GetAllConnectedCount() const
		{
			return serverCore.GetAllConnectedCount();
		}

		[[nodiscard]]
		unsigned int GetAllDisconnectedCount() const
		{
			return serverCore.GetAllDisconnectedCount();
		}

		[[nodiscard]]
		unsigned int GetAllDisconnectedByRetransmissionCount() const
		{
			return serverCore.GetAllDisconnectedByRetransmissionCount();
		}

	private:
		MultiSocketRUDPCore serverCore;
		std::wstring sessionBrokerOptionPath;
	};

	struct ClientProcessResult
	{
		bool completed{ false };
		DWORD exitCode{ static_cast<DWORD>(-1) };
		std::string output{};
	};

	class ClientHarnessProcess
	{
	public:
		~ClientHarnessProcess()
		{
			Close();
		}

		bool Start(const std::vector<std::wstring>& args)
		{
			SECURITY_ATTRIBUTES securityAttributes{};
			securityAttributes.nLength = sizeof(securityAttributes);
			securityAttributes.bInheritHandle = TRUE;

			HANDLE writeHandle = nullptr;
			if (not CreatePipe(&readHandle, &writeHandle, &securityAttributes, 0))
			{
				return false;
			}

			SetHandleInformation(readHandle, HANDLE_FLAG_INHERIT, 0);

			STARTUPINFOW startupInfo{};
			startupInfo.cb = sizeof(startupInfo);
			startupInfo.dwFlags = STARTF_USESTDHANDLES;
			startupInfo.hStdOutput = writeHandle;
			startupInfo.hStdError = writeHandle;
			startupInfo.hStdInput = GetStdHandle(STD_INPUT_HANDLE);

			std::wstring commandLine = L"\"" + GetHarnessPath() + L"\"";
			for (const auto& arg : args)
			{
				commandLine += L" \"" + arg + L"\"";
			}

			std::vector<wchar_t> mutableCommandLine(commandLine.begin(), commandLine.end());
			mutableCommandLine.push_back(L'\0');

			const bool created = CreateProcessW(
				nullptr,
				mutableCommandLine.data(),
				nullptr,
				nullptr,
				TRUE,
				CREATE_NO_WINDOW,
				nullptr,
				nullptr,
				&startupInfo,
				&processInfo
			) == TRUE;

			CloseHandle(writeHandle);
			if (not created)
			{
				Close();
			}

			return created;
		}

		ClientProcessResult Wait(const std::chrono::milliseconds timeout)
		{
			ClientProcessResult result;
			if (processInfo.hProcess == nullptr)
			{
				return result;
			}

			const DWORD waitResult = WaitForSingleObject(processInfo.hProcess, static_cast<DWORD>(timeout.count()));
			if (waitResult == WAIT_OBJECT_0)
			{
				result.completed = true;
				GetExitCodeProcess(processInfo.hProcess, &result.exitCode);
			}
			else if (waitResult == WAIT_TIMEOUT)
			{
				result.output = "Client harness timed out; terminating the process.\n";
				if (TerminateProcess(processInfo.hProcess, 1) == FALSE)
				{
					result.output += "TerminateProcess failed with error " +
						std::to_string(GetLastError()) + ".\n";
				}
				const DWORD terminationWait = WaitForSingleObject(processInfo.hProcess, 5000);
				if (terminationWait != WAIT_OBJECT_0)
				{
					result.output += "Client harness did not exit within 5 seconds after termination.\n";
				}
				result.completed = false;
				GetExitCodeProcess(processInfo.hProcess, &result.exitCode);
			}
			else
			{
				const DWORD waitError = GetLastError();
				result.output = "WaitForSingleObject failed with error " +
					std::to_string(waitError) + ".\n";
				TerminateProcess(processInfo.hProcess, 1);
				WaitForSingleObject(processInfo.hProcess, 5000);
				GetExitCodeProcess(processInfo.hProcess, &result.exitCode);
			}

			result.output += ReadAvailableOutput();
			Close();
			return result;
		}

	private:
		static std::wstring GetHarnessPath()
		{
			std::array<wchar_t, MAX_PATH> modulePath{};
			GetModuleFileNameW(nullptr, modulePath.data(), static_cast<DWORD>(modulePath.size()));
			return (std::filesystem::path(modulePath.data()).parent_path() / L"IntegrationClientHarness.exe").wstring();
		}

		std::string ReadAvailableOutput()
		{
			std::string output;
			if (readHandle == nullptr)
			{
				return output;
			}

			char buffer[512];
			// Do not wait for EOF: an inherited writer handle can otherwise block test cleanup indefinitely.
			while (true)
			{
				DWORD availableBytes = 0;
				if (not PeekNamedPipe(readHandle, nullptr, 0, nullptr, &availableBytes, nullptr) ||
					availableBytes == 0)
				{
					break;
				}

				const DWORD bytesToRead = (std::min)(
					availableBytes,
					static_cast<DWORD>(sizeof(buffer)));
				DWORD bytesRead = 0;
				if (not ReadFile(readHandle, buffer, bytesToRead, &bytesRead, nullptr) ||
					bytesRead == 0)
				{
					break;
				}
				output.append(buffer, buffer + bytesRead);
			}

			return output;
		}

		void Close()
		{
			if (processInfo.hThread != nullptr)
			{
				CloseHandle(processInfo.hThread);
				processInfo.hThread = nullptr;
			}

			if (processInfo.hProcess != nullptr)
			{
				CloseHandle(processInfo.hProcess);
				processInfo.hProcess = nullptr;
			}

			if (readHandle != nullptr)
			{
				CloseHandle(readHandle);
				readHandle = nullptr;
			}
		}

	private:
		PROCESS_INFORMATION processInfo{};
		HANDLE readHandle{ nullptr };
	};

	class IntegrationFixture : public ::testing::Test
	{
	protected:
		static void SetUpTestSuite()
		{
			WSADATA wsaData{};
			ASSERT_EQ(WSAStartup(MAKEWORD(2, 2), &wsaData), 0);
		}

		static void TearDownTestSuite()
		{
			WSACleanup();
		}

		void SetUp() override
		{
			ASSERT_TRUE(HasTestCertificateFile())
				<< "Missing IntegrationTest\\\\" << TEST_CERT_FILE_NAME << ". Run Tool\\\\ForTLS\\\\CreateDevTLSPfx.bat first.";

			GetSessionStats().Reset();

			optionFiles = CreateTestOptionFiles();
			ASSERT_TRUE(optionFiles.has_value());

			server = std::make_unique<IntegrationServerHarness>(optionFiles->sessionBrokerOptionPath.wstring());
			serverStarted = server->Start();
			ASSERT_TRUE(serverStarted);
		}

		void RemoveOptionFiles() const
		{
			if (optionFiles.has_value())
			{
				std::error_code errorCode;
				std::filesystem::remove(optionFiles->sessionBrokerOptionPath, errorCode);
				std::filesystem::remove(optionFiles->clientSessionGetterOptionPath, errorCode);
			}
		}

		void TearDown() override
		{
			if (server != nullptr && serverStarted)
			{
				std::cout << "[IntegrationTest] stopping server" << std::endl;
				server->Stop();
				std::cout << "[IntegrationTest] server stopped" << std::endl;
			}

			RemoveOptionFiles();

#if _DEBUG
			RUDPSession::SetReservedSessionTimeoutMsForTest(30000);
#endif
			if (not serverStarted)
			{
				Logger::GetInstance().StopLoggerThread();
			}
		}

		ClientProcessResult RunClientScenario(const std::vector<std::wstring>& args, const std::chrono::milliseconds timeout)
		{
			ClientHarnessProcess process;
			const auto fullArgs = BuildClientArgs(args);
			EXPECT_TRUE(process.Start(fullArgs));
			return process.Wait(timeout);
		}

		std::vector<std::wstring> BuildClientArgs(const std::vector<std::wstring>& args) const
		{
			std::vector<std::wstring> fullArgs = args;
			fullArgs.emplace_back(L"--client-session-getter-option");
			fullArgs.emplace_back(optionFiles->clientSessionGetterOptionPath.wstring());
			return fullArgs;
		}

		static bool WaitUntil(const std::chrono::milliseconds timeout, const auto& predicate)
		{
			const auto deadline = std::chrono::steady_clock::now() + timeout;
			while (std::chrono::steady_clock::now() < deadline)
			{
				if (predicate())
				{
					return true;
				}

				Sleep(10);
			}

			return predicate();
		}

	protected:
		std::unique_ptr<IntegrationServerHarness> server;
		std::optional<TestOptionFiles> optionFiles;
		bool serverStarted{ false };
	};

	// Allow scheduling jitter, but less than the 3s delay before the incomplete record.
	constexpr auto BROKER_CLOSE_TIMEOUT = TLSHelper::BROKER_NEGOTIATION_TIMEOUT + 2s;

	class IdleBrokerConnection
	{
	public:
		~IdleBrokerConnection() { Close(); }
		IdleBrokerConnection() = default;
		IdleBrokerConnection(const IdleBrokerConnection&) = delete;
		IdleBrokerConnection& operator=(const IdleBrokerConnection&) = delete;

		bool Connect(const unsigned short port)
		{
			clientSocket = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
			if (clientSocket == INVALID_SOCKET)
			{
				return false;
			}
			sockaddr_in address{};
			address.sin_family = AF_INET;
			address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
			address.sin_port = htons(port);
			return connect(clientSocket, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) == 0;
		}

		bool SendIncompleteTlsRecord() const
		{
			// TLS 1.2 handshake record header advertising a body that never arrives.
			constexpr char HEADER[] = { 0x16, 0x03, 0x03, 0x10, 0x00 };
			return send(clientSocket, HEADER, sizeof(HEADER), 0) == sizeof(HEADER);
		}

		bool CompleteTlsAndSendVersion(const std::optional<uint32_t> version) const
		{
			TLSHelper::TLSHelperClient tls;
			const DWORD timeoutMs = 6000;
			setsockopt(clientSocket, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeoutMs), sizeof(timeoutMs));
			return tls.Initialize() && tls.Handshake(clientSocket) &&
				(not version.has_value() || tls.SendProtocolVersion(clientSocket, *version));
		}

		bool WaitForClose(const long timeoutSeconds) const
		{
			return WaitForCloseUntil(std::chrono::steady_clock::now() + std::chrono::seconds(timeoutSeconds));
		}

		// All sockets in a batch share the same deadline, including time spent waiting on earlier sockets.
		bool WaitForCloseUntil(const std::chrono::steady_clock::time_point deadline) const
		{
			const auto remaining = deadline - std::chrono::steady_clock::now();
			if (remaining <= 0s)
			{
				return false;
			}
			const auto seconds = std::chrono::duration_cast<std::chrono::seconds>(remaining);
			const auto micros = std::chrono::duration_cast<std::chrono::microseconds>(remaining - seconds);
			timeval timeout{ static_cast<long>(seconds.count()), static_cast<long>(micros.count()) };
			fd_set readable{};
			FD_SET(clientSocket, &readable);
			if (select(0, &readable, nullptr, nullptr, &timeout) != 1)
			{
				return false;
			}
			char byte{};
			const int received = recv(clientSocket, &byte, 1, 0);
			return received == 0 || (received == SOCKET_ERROR && WSAGetLastError() == WSAECONNRESET);
		}

		void Close()
		{
			if (clientSocket != INVALID_SOCKET)
			{
				closesocket(clientSocket);
				clientSocket = INVALID_SOCKET;
			}
		}

	private:
		SOCKET clientSocket = INVALID_SOCKET;
	};

	TEST_F(IntegrationFixture, UnsupportedProtocolVersionDoesNotReserveSession)
	{
		const auto unusedBefore = server->GetUnusedSessionCount();
		IdleBrokerConnection client;
		ASSERT_TRUE(client.Connect(optionFiles->brokerPort));
		ASSERT_TRUE(client.CompleteTlsAndSendVersion(RUDP_PROTOCOL_VERSION - 1));
		EXPECT_TRUE(client.WaitForClose(3));
		EXPECT_EQ(server->GetUnusedSessionCount(), unusedBefore);
		EXPECT_EQ(server->GetAllConnectedCount(), 0);
		EXPECT_EQ(GetSessionStats().connectedCount.load(), 0);
		IdleBrokerConnection legacyClient;
		const auto deadline = std::chrono::steady_clock::now() + BROKER_CLOSE_TIMEOUT;
		ASSERT_TRUE(legacyClient.Connect(optionFiles->brokerPort));
		ASSERT_TRUE(legacyClient.CompleteTlsAndSendVersion(std::nullopt));
		EXPECT_TRUE(legacyClient.WaitForCloseUntil(deadline));
		EXPECT_EQ(server->GetUnusedSessionCount(), unusedBefore);
	}

	TEST_F(IntegrationFixture, IdleAndIncompleteTlsConnectionsTimeOutAndWorkersAcceptNewClients)
	{
		std::array<IdleBrokerConnection, 4> idleClients;
		const auto deadline = std::chrono::steady_clock::now() + BROKER_CLOSE_TIMEOUT;
		for (auto& client : idleClients)
		{
			ASSERT_TRUE(client.Connect(optionFiles->brokerPort));
		}
		Sleep(3000);
		ASSERT_TRUE(idleClients.front().SendIncompleteTlsRecord());
		for (size_t clientIndex = 0; clientIndex < idleClients.size(); ++clientIndex)
		{
			EXPECT_TRUE(idleClients[clientIndex].WaitForCloseUntil(deadline))
				<< "clientIndex=" << clientIndex << ", timeoutMs=" << BROKER_CLOSE_TIMEOUT.count();
		}
		const auto result = RunClientScenario({ L"--scenario", L"connect" }, 45s);
		EXPECT_TRUE(result.completed);
		EXPECT_EQ(result.exitCode, 0u) << result.output;
	}

	TEST_F(IntegrationFixture, StopServerWaitsForPendingReleaseAndDrainsOtherReservation)
	{
		const auto poolSize = server->GetUnusedSessionCount();
		auto* pending = server->ReserveSession();
		ASSERT_NE(pending, nullptr);
		auto* other = server->ReserveSession();
		ASSERT_NE(other, nullptr);
		ASSERT_EQ(server->GetUnusedSessionCount(), poolSize - 2);

		// Hold one completion across shutdown. Only StopServer can close the other reservation.
		RUDPSessionBehaviorAccess::BeginIOCompletion(*pending);
		RUDPSessionBehaviorAccess::AbortReservedSession(*pending);
		auto stopResult = std::async(std::launch::async, [this] { server->Stop(); });
		const bool otherReturned = WaitUntil(5s, [&] {
			return server->GetUnusedSessionCount() == poolSize - 1 &&
				other->GetSessionState() == SESSION_STATE::DISCONNECTED;
		});
		const auto status = stopResult.wait_for(0ms);
		if (status == std::future_status::timeout)
		{
			RUDPSessionBehaviorAccess::CompleteIOCompletion(*pending);
		}
		const auto stopTimeout = std::chrono::milliseconds(LOGIC_THREAD_STOP_SLEEP_TIME) + 5s;
		if (stopResult.wait_for(stopTimeout) != std::future_status::ready)
		{
			// CI runs each case in its own process. Unwinding would block in the async future destructor.
			std::cerr << "[IntegrationTest] StopServer timed out after " << stopTimeout.count()
				<< " ms, otherReservationReturned=" << otherReturned << std::endl;
			RemoveOptionFiles();
			ExitProcess(ERROR_TIMEOUT);
		}
		stopResult.get();
		serverStarted = false;
		EXPECT_TRUE(otherReturned);
		EXPECT_EQ(status, std::future_status::timeout);
		EXPECT_EQ(GetSessionStats().disconnectedCount.load(), 0);
		EXPECT_EQ(GetSessionStats().releasedCount.load(), 0);
	}

	TEST_F(IntegrationFixture, StopServerCancelsIdleTlsConnectionsAndClosesQueuedSockets)
	{
		std::array<IdleBrokerConnection, 8> idleClients;
		for (auto& client : idleClients)
		{
			ASSERT_TRUE(client.Connect(optionFiles->brokerPort));
		}
		// Allow workers to enter TLS receive; the remaining sockets stay queued.
		Sleep(200);
		auto stopResult = std::async(std::launch::async, [this]() { server->Stop(); });
		for (size_t clientIndex = 0; clientIndex < idleClients.size(); ++clientIndex)
		{
			auto& client = idleClients[clientIndex];
			const auto waitStarted = std::chrono::steady_clock::now();
			const bool closed = client.WaitForClose(1);
			const auto waitedMs = std::chrono::duration_cast<std::chrono::milliseconds>(
				std::chrono::steady_clock::now() - waitStarted).count();
			EXPECT_TRUE(closed) << "clientIndex=" << clientIndex << ", waitedMs=" << waitedMs;
			// Close locally even on failure so a regression cannot strand teardown.
			client.Close();
		}
		stopResult.get();
		serverStarted = false;
	}

	TEST_F(IntegrationFixture, ConnectHandshakeCompletesAndSessionCountsUpdate)
	{
		ClientHarnessProcess process;
		ASSERT_TRUE(process.Start(BuildClientArgs({ L"--scenario", L"connect" })));

		EXPECT_TRUE(WaitUntil(5s, [this]()
		{
			return server->GetConnectedSessionCount() == 1 &&
				server->GetAllConnectedCount() == 1 &&
				GetSessionStats().connectedCount.load(std::memory_order_relaxed) == 1;
		}));

		const auto result = process.Wait(45s);
		EXPECT_TRUE(result.completed);
		EXPECT_EQ(result.exitCode, 0u) << result.output;
	}

	TEST_F(IntegrationFixture, ReservedSessionReturnsToPoolAfterTimeout)
	{
#if _DEBUG
		RUDPSession::SetReservedSessionTimeoutMsForTest(300);
		const unsigned short unusedBefore = server->GetUnusedSessionCount();

		ClientHarnessProcess process;
		ASSERT_TRUE(process.Start(BuildClientArgs({ L"--scenario", L"reserve-timeout" })));

		EXPECT_TRUE(WaitUntil(2s, [this, unusedBefore]()
		{
			return server->GetUnusedSessionCount() == unusedBefore - 1;
		}));

		EXPECT_TRUE(WaitUntil(5s, [this, unusedBefore]()
		{
			return server->GetUnusedSessionCount() == unusedBefore;
		}));

		const auto result = process.Wait(35s);
		EXPECT_TRUE(result.completed);
		EXPECT_EQ(result.exitCode, 0u) << result.output;
		EXPECT_EQ(server->GetAllConnectedCount(), 0u);
		EXPECT_EQ(server->GetAllDisconnectedCount(), 0u);
#else
		GTEST_SKIP() << "Reserved session timeout override is available only in Debug builds.";
#endif
	}

	TEST_F(IntegrationFixture, RequestResponseRoundTripReturnsExpectedPayload)
	{
		ClientHarnessProcess process;
		ASSERT_TRUE(process.Start(BuildClientArgs({ L"--scenario", L"echo", L"integration-echo" })));

		EXPECT_TRUE(WaitUntil(5s, []()
		{
			return GetSessionStats().echoRequestCount.load(std::memory_order_relaxed) == 1;
		}));

		const auto result = process.Wait(45s);
		EXPECT_TRUE(result.completed);
		EXPECT_EQ(result.exitCode, 0u) << result.output;

		std::scoped_lock lock(GetSessionStats().lastEchoMutex);
		EXPECT_EQ(GetSessionStats().lastEchoRequest, "integration-echo");
	}

	TEST_F(IntegrationFixture, PingPongRoundTripUsesRegisteredApplicationHandler)
	{
		ClientHarnessProcess process;
		ASSERT_TRUE(process.Start(BuildClientArgs({ L"--scenario", L"ping" })));

		const auto result = process.Wait(45s);
		EXPECT_TRUE(result.completed);
		EXPECT_EQ(result.exitCode, 0u) << result.output;
		EXPECT_EQ(GetSessionStats().pingRequestCount.load(std::memory_order_relaxed), 1);
	}

	TEST_F(IntegrationFixture, ReleasedSessionIdReturnsToRotationAndIsReusedAfterPoolCycle)
	{
		const unsigned short unusedBefore = server->GetUnusedSessionCount();
		ClientHarnessProcess disconnectProcess;
		ASSERT_TRUE(disconnectProcess.Start(BuildClientArgs({ L"--scenario", L"disconnect" })));

		ASSERT_TRUE(WaitUntil(25s, [this, unusedBefore]()
		{
			return GetSessionStats().releasedCount.load(std::memory_order_relaxed) == 1 &&
				server->GetUnusedSessionCount() == unusedBefore;
		}));

		const auto disconnectResult = disconnectProcess.Wait(45s);
		ASSERT_TRUE(disconnectResult.completed);
		ASSERT_EQ(disconnectResult.exitCode, 0u) << disconnectResult.output;

		ClientHarnessProcess poolCycleProcess;
		ASSERT_TRUE(poolCycleProcess.Start(BuildClientArgs(
			{ L"--scenario", L"multi-echo", std::to_wstring(unusedBefore) })));

		const auto poolCycleResult = poolCycleProcess.Wait(70s);
		ASSERT_TRUE(poolCycleResult.completed);
		ASSERT_EQ(poolCycleResult.exitCode, 0u) << poolCycleResult.output;
		ASSERT_EQ(
			GetSessionStats().echoRequestCount.load(std::memory_order_relaxed),
			unusedBefore);

		std::scoped_lock lock(GetSessionStats().connectedSessionIdsMutex);
		ASSERT_EQ(
			GetSessionStats().connectedSessionIds.size(),
			static_cast<size_t>(unusedBefore) + 1);
		const SessionIdType releasedSessionId = GetSessionStats().connectedSessionIds.front();
		const auto reusedCount = std::count(
			GetSessionStats().connectedSessionIds.cbegin() + 1,
			GetSessionStats().connectedSessionIds.cend(),
			releasedSessionId);
		EXPECT_EQ(reusedCount, 1);
	}

	TEST_F(IntegrationFixture, MissingReplyAckTriggersServerRetransmissionDisconnect)
	{
		// Drop SEND_REPLY ACKs so the server exercises the real dead-heap
		// retransmission path, including dynamic RTO backoff and final disconnect.
		ClientHarnessProcess process;
		ASSERT_TRUE(process.Start(BuildClientArgs({ L"--scenario", L"drop-ack" })));
		std::cout << "[IntegrationTest] drop-ack client started" << std::endl;

		const bool retransmissionDisconnectObserved = WaitUntil(30s, [this]()
		{
			return server->GetAllDisconnectedByRetransmissionCount() == 1;
		});
		EXPECT_TRUE(retransmissionDisconnectObserved);
		std::cout << "[IntegrationTest] retransmission disconnect observed="
			<< std::boolalpha << retransmissionDisconnectObserved << std::endl;

		const auto result = process.Wait(60s);
		std::cout << "[IntegrationTest] drop-ack client wait completed="
			<< std::boolalpha << result.completed << " exitCode=" << result.exitCode << std::endl;
		EXPECT_TRUE(result.completed);
		EXPECT_EQ(result.exitCode, 0u) << result.output;
	}

	TEST_F(IntegrationFixture, ClientDisconnectReleasesSessionAndUpdatesCounts)
	{
		ClientHarnessProcess process;
		ASSERT_TRUE(process.Start(BuildClientArgs({ L"--scenario", L"disconnect" })));

		EXPECT_TRUE(WaitUntil(25s, [this]()
		{
			return server->GetAllDisconnectedCount() == 1 &&
				GetSessionStats().disconnectedCount.load(std::memory_order_relaxed) == 1 &&
				GetSessionStats().releasedCount.load(std::memory_order_relaxed) == 1;
		}));

		const auto result = process.Wait(45s);
		EXPECT_TRUE(result.completed);
		EXPECT_EQ(result.exitCode, 0u) << result.output;
		EXPECT_EQ(server->GetConnectedSessionCount(), 0);
	}

	TEST_F(IntegrationFixture, ClientStopScenarioCompletesWithoutForcedTermination)
	{
		const auto result = RunClientScenario({ L"--scenario", L"stop" }, 45s);

		EXPECT_TRUE(result.completed);
		EXPECT_EQ(result.exitCode, 0u) << result.output;
	}

	TEST_F(IntegrationFixture, UnreliableOnlyTrafficKeepsClientAliveWithoutReliableConsumption)
	{
		const auto coreOptions = optionFiles->clientSessionGetterOptionPath.wstring() + L".core.txt";
		ASSERT_TRUE(WriteUtf16TextFile(coreOptions,
			L":CORE\n{\nMAX_PACKET_RETRANSMISSION_COUNT = 3\nRETRANSMISSION_MS = 50\n"
			L"SERVER_ALIVE_CHECK_MS = 500\nUNRELIABLE_QUEUE_CAPACITY = 64\n}\n"));
		const auto result = RunClientScenario({ L"--scenario", L"unreliable-only",
			L"--client-core-option", coreOptions }, 45s);
		std::error_code error;
		std::filesystem::remove(coreOptions, error);
		EXPECT_TRUE(result.completed);
		EXPECT_EQ(result.exitCode, 0u) << result.output;
	}

	TEST_F(IntegrationFixture, ReliableAndUnreliableChannelsRoundTripAndStop)
	{
		const auto result = RunClientScenario({ L"--scenario", L"mixed-channels" }, 45s);
		ASSERT_TRUE(result.completed);
		EXPECT_EQ(result.exitCode, 0u);
		EXPECT_EQ(GetSessionStats().echoRequestCount.load(), 4);
	}

	TEST_F(IntegrationFixture, MultipleClientsConnectAndEchoConcurrently)
	{
		ClientHarnessProcess process;
		ASSERT_TRUE(process.Start(BuildClientArgs({ L"--scenario", L"multi-echo", L"3" })));

		EXPECT_TRUE(WaitUntil(10s, [this]()
		{
			return server->GetAllConnectedCount() == 3 &&
				GetSessionStats().echoRequestCount.load(std::memory_order_relaxed) == 3;
		}));

		const auto result = process.Wait(70s);
		EXPECT_TRUE(result.completed);
		EXPECT_EQ(result.exitCode, 0u) << result.output;
	}

	TEST_F(IntegrationFixture, ConcurrentTrafficDisconnectAndSessionReuseAcrossWaves)
	{
		constexpr int CLIENT_COUNT = 4;
		constexpr int MESSAGE_COUNT = 8;
		const auto unusedBefore = server->GetUnusedSessionCount();
		ASSERT_GE(unusedBefore, CLIENT_COUNT);
		// Exceed the pool size while keeping the same server alive to force ID reuse.
		const int waveCount = unusedBefore / CLIENT_COUNT + 1;
		for (int wave = 0; wave < waveCount; ++wave)
		{
			SCOPED_TRACE(wave);
			std::cout << "[IntegrationTest] concurrent wave " << wave + 1 << '/' << waveCount << std::endl;
			const auto result = RunClientScenario({ L"--scenario", L"concurrent-echo-disconnect" }, 70s);
			ASSERT_TRUE(result.completed) << result.output;
			ASSERT_EQ(result.exitCode, 0u) << result.output;
			const int expectedClients = (wave + 1) * CLIENT_COUNT;
			ASSERT_TRUE(WaitUntil(25s, [this, unusedBefore, expectedClients]()
			{
				return server->GetConnectedSessionCount() == 0 &&
					server->GetUnusedSessionCount() == unusedBefore &&
					GetSessionStats().releasedCount.load(std::memory_order_relaxed) == expectedClients;
			}));
			EXPECT_EQ(server->GetAllConnectedCount(), expectedClients);
			EXPECT_EQ(server->GetAllDisconnectedCount(), expectedClients);
			EXPECT_EQ(GetSessionStats().echoRequestCount.load(std::memory_order_relaxed), expectedClients * MESSAGE_COUNT);
		}
		std::scoped_lock lock(GetSessionStats().connectedSessionIdsMutex);
		auto sessionIds = GetSessionStats().connectedSessionIds;
		ASSERT_EQ(sessionIds.size(), static_cast<size_t>(waveCount * CLIENT_COUNT));
		std::sort(sessionIds.begin(), sessionIds.end());
		EXPECT_NE(std::adjacent_find(sessionIds.begin(), sessionIds.end()), sessionIds.end());
	}

	TEST_F(IntegrationFixture, ClientRestartRejectsOldSerializerAndConcurrentStopWaitsForCleanup)
	{
		const auto result = RunClientScenario({ L"--scenario", L"lifecycle-restart" }, 90s);
		ASSERT_TRUE(result.completed);
		EXPECT_EQ(result.exitCode, 0u) << result.output;
	}

	TEST_F(IntegrationFixture, ClientConnectRetryExhaustionCompletesAutomaticCleanup)
	{
		const auto result = RunClientScenario({ L"--scenario", L"connect-timeout" }, 45s);
		ASSERT_TRUE(result.completed);
		EXPECT_EQ(result.exitCode, 0u) << result.output;
	}

	TEST_F(IntegrationFixture, OrderedBurstRoundTripPreservesApplicationOrder)
	{
		ClientHarnessProcess process;
		ASSERT_TRUE(process.Start(BuildClientArgs({ L"--scenario", L"ordered-burst" })));

		EXPECT_TRUE(WaitUntil(10s, []()
		{
			return GetSessionStats().orderedRequestCount.load(std::memory_order_relaxed) == 5;
		}));

		const auto result = process.Wait(45s);
		EXPECT_TRUE(result.completed);
		EXPECT_EQ(result.exitCode, 0u) << result.output;
	}
}

namespace
{
    class TlsHandshakeBufferProbe final : public TLSHelper::TLSHelperClient
    {
    public:
        void PreserveCompletedReceive(std::vector<char> inReceived, unsigned long inExtraBytes)
        {
            SecBuffer extra{};
            extra.BufferType = inExtraBytes ? SECBUFFER_EXTRA : SECBUFFER_EMPTY;
            extra.cbBuffer = inExtraBytes;
            // EXTRA is a byte count: retaining it must not require a returned data pointer.
            PreserveExtraHandshakeData(inReceived, extra);
            pendingHandshakeData = std::move(inReceived);
        }
    };

    TEST(TlsHandshakeBuffer, FullAndPartialVersionRecordsSurviveHandshakeCompletion)
    {
        const std::vector<char> received{'H', 'S', 0, 0, 0, 2};
        for (const unsigned long extraBytes : {2UL, 4UL})
        {
            TlsHandshakeBufferProbe helper;
            helper.PreserveCompletedReceive(received, extraBytes);
            const std::vector<char> expected(received.end() - extraBytes, received.end());
            EXPECT_EQ(helper.TakePendingHandshakeData(), expected);
            EXPECT_TRUE(helper.TakePendingHandshakeData().empty());
        }
    }

    TEST(TlsHandshakeBuffer, AReceiveConsumedByHandshakeLeavesNoApplicationPayload)
    {
        TlsHandshakeBufferProbe helper;
        helper.PreserveCompletedReceive({'H', 'S'}, 0);
        EXPECT_TRUE(helper.TakePendingHandshakeData().empty());
    }
}
