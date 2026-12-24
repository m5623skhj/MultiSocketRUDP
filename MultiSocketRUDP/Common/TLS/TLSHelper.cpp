#include "PreCompile.h"
#include "TLSHelper.h"
#include <utility>
#include <vector>
#include <chrono>

namespace TLSHelper
{
    bool TLSHelperBase::ApplyRemainingTimeout(SOCKET socket) const
    {
        if (connectionDeadline == (std::chrono::steady_clock::time_point::max)()) return true;
        const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
            connectionDeadline - std::chrono::steady_clock::now()).count();
        if (remaining <= 0) { WSASetLastError(WSAETIMEDOUT); return false; }
        const DWORD timeout = static_cast<DWORD>(remaining);
        return setsockopt(socket, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout), sizeof(timeout)) == 0
            && setsockopt(socket, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&timeout), sizeof(timeout)) == 0;
    }

	bool TLSHelperBase::SendProtocolVersion(const SOCKET socket, const uint32_t version)
	{
		protocolVersionSendResult = {};
		const char plain[4] = { static_cast<char>(version >> 24), static_cast<char>(version >> 16),
			static_cast<char>(version >> 8), static_cast<char>(version) };
		std::vector<char> encrypted(streamSizes.cbHeader + sizeof(plain) + streamSizes.cbTrailer);
		size_t size{};
		if (not EncryptData(plain, sizeof(plain), encrypted.data(), size))
		{
			protocolVersionSendResult.reason = "encrypt-failed";
			return false;
		}

		for (size_t sent = 0; sent < size;)
		{
			if (!ApplyRemainingTimeout(socket))
			{
				protocolVersionSendResult.socketError = WSAGetLastError();
				protocolVersionSendResult.reason = protocolVersionSendResult.socketError == WSAETIMEDOUT
					? "timeout" : "socket-timeout-setup-failed";
				return false;
			}
			const int result = send(socket, encrypted.data() + sent, static_cast<int>(size - sent), 0);
			if (result <= 0)
			{
				protocolVersionSendResult.socketError = result == SOCKET_ERROR ? WSAGetLastError() : 0;
				protocolVersionSendResult.reason = result == 0 ? "peer-closed"
					: protocolVersionSendResult.socketError == WSAETIMEDOUT ? "timeout" : "socket-send-failed";
				return false;
			}

			sent += result;
		}

		protocolVersionSendResult.reason = "succeeded";
		return true;
	}

	bool TLSHelperBase::ReceiveProtocolVersion(const SOCKET socket, const uint32_t expectedVersion, const std::stop_token& stopToken)
	{
		protocolVersionResult = {};
		const auto fail = [&](const char* inReason, int inSocketError = 0)
		{
			protocolVersionResult.reason = inReason;
			protocolVersionResult.socketError = inSocketError;
			return false;
		};

		const auto deadline = connectionDeadline == (std::chrono::steady_clock::time_point::max)()
            ? std::chrono::steady_clock::now() + BROKER_NEGOTIATION_TIMEOUT : connectionDeadline;
		auto encrypted = TakePendingHandshakeData();
		std::vector<char> plain;
		constexpr size_t MAX_VERSION_STREAM = 65536;
		std::vector<char> decoded(MAX_VERSION_STREAM);
		size_t totalEncrypted = encrypted.size();
		if (totalEncrypted > MAX_VERSION_STREAM)
		{
			return fail("version-stream-too-large");
		}

		while (not stopToken.stop_requested() && std::chrono::steady_clock::now() < deadline)
		{
			// The final handshake recv may already contain all or part of the version record.
			// Consume it before polling the socket; an incomplete record remains for the next recv.
			if (not encrypted.empty())
			{
				size_t size{};
				const auto result = DecryptDataStream(encrypted, decoded.data(), size);
				if (result == TlsDecryptResult::Error)
				{
					return fail("tls-decrypt-failed");
				}

				if (result == TlsDecryptResult::CloseNotify)
				{
					return fail("tls-peer-closed");
				}

				protocolVersionResult.plainBytes = plain.size() + size;
				if (protocolVersionResult.plainBytes > 4)
				{
					return fail("invalid-version-length");
				}

				plain.insert(plain.end(), decoded.begin(), decoded.begin() + size);
				if (plain.size() == 4)
				{
					uint32_t version{};
					for (const unsigned char value : plain)
					{
						version = (version << 8) | value;
					}

					protocolVersionResult.receivedVersion = version;
					if (version != expectedVersion)
					{
						return fail("version-mismatch");
					}

					if (not encrypted.empty())
					{
						return fail("unexpected-data-after-version");
					}

					protocolVersionResult.reason = "succeeded";
					return true;
				}
			}

			fd_set readable{};
			FD_SET(socket, &readable);
			timeval timeout{ 0, 100000 };
			const int ready = select(0, &readable, nullptr, nullptr, &timeout);
			if (ready == SOCKET_ERROR)
			{
				return fail("socket-select-failed", WSAGetLastError());
			}

			if (ready == 0)
			{
				continue;
			}

			char bytes[4096];
			if (!ApplyRemainingTimeout(socket)) return fail("timeout", WSAETIMEDOUT);
			const int received = recv(socket, bytes, sizeof(bytes), 0);
			if (received == 0)
			{
				return fail("peer-closed");
			}

			if (received < 0)
			{
				return fail("socket-receive-failed", WSAGetLastError());
			}

			totalEncrypted += static_cast<size_t>(received);
			if (totalEncrypted > MAX_VERSION_STREAM)
			{
				return fail("version-stream-too-large");
			}

			encrypted.insert(encrypted.end(), bytes, bytes + received);
		}

		return fail(stopToken.stop_requested() ? "cancelled"
			: plain.empty() ? "version-not-received" : "version-incomplete");
	}

    namespace
    {
        constexpr size_t HANDSHAKE_BUFFER_SIZE = 4096;

        std::uint64_t HandshakeUtcMs()
        {
            return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::system_clock::now().time_since_epoch()).count());
        }

        // TLS record header, handshake header and legacy_version precede the 32-byte public random.
        std::optional<std::uint64_t> ClientHelloTag(const char* inBytes, const size_t inSize) noexcept
        {
            constexpr size_t RANDOM_OFFSET = 11;
            constexpr size_t RANDOM_SIZE = 32;
            if (inSize < RANDOM_OFFSET + RANDOM_SIZE) return std::nullopt;
            const auto* bytes = reinterpret_cast<const unsigned char*>(inBytes);
            const auto recordLength = (bytes[3] << 8) | bytes[4];
            const auto messageLength = (bytes[6] << 16) | (bytes[7] << 8) | bytes[8];
            if (bytes[0] != 22 || bytes[1] != 3 || bytes[5] != 1 || bytes[9] != 3
                || recordLength < 38 || messageLength < 34) return std::nullopt;
            std::uint64_t tag = 14695981039346656037ULL;
            for (size_t index = RANDOM_OFFSET; index < RANDOM_OFFSET + RANDOM_SIZE; ++index)
            {
                tag ^= bytes[index];
                tag *= 1099511628211ULL;
            }
            return tag;
        }

        class ContextBufferGuard
        {
        public:
            explicit ContextBufferGuard(SecBuffer& inBuffer)
                : buffer(inBuffer)
            {
            }

            ~ContextBufferGuard()
            {
                if (buffer.pvBuffer)
                {
                    FreeContextBuffer(buffer.pvBuffer);
                }
            }

            ContextBufferGuard(const ContextBufferGuard&) = delete;
            ContextBufferGuard& operator=(const ContextBufferGuard&) = delete;

        private:
            SecBuffer& buffer;
        };
    }

    TLSHelperBase::TLSHelperBase()
    {
        ZeroMemory(&credHandle, sizeof(credHandle));
        ZeroMemory(&ctxtHandle, sizeof(ctxtHandle));
    }

    TLSHelperBase::~TLSHelperBase()
    {
        // A timed-out or cancelled handshake may already own a partial context.
        if (ctxtHandle.dwLower || ctxtHandle.dwUpper)
        {
            DeleteSecurityContext(&ctxtHandle);
        }

        if (credHandle.dwLower || credHandle.dwUpper)
        {
            FreeCredentialsHandle(&credHandle);
        }
    }

    bool TLSHelperBase::EncryptData(const char* plainData, const size_t plainSize, char* encryptedBuffer, size_t& encryptedSize)
    {
        if (not handshakeCompleted)
        {
            lastStatus = SEC_E_INVALID_HANDLE;
            return false;
        }

        memcpy(encryptedBuffer + streamSizes.cbHeader, plainData, plainSize);

        SecBuffer buffers[4];
        buffers[0].BufferType = SECBUFFER_STREAM_HEADER;
        buffers[0].pvBuffer = encryptedBuffer;
        buffers[0].cbBuffer = streamSizes.cbHeader;

        buffers[1].BufferType = SECBUFFER_DATA;
        buffers[1].pvBuffer = encryptedBuffer + streamSizes.cbHeader;
        buffers[1].cbBuffer = static_cast<unsigned long>(plainSize);

        buffers[2].BufferType = SECBUFFER_STREAM_TRAILER;
        buffers[2].pvBuffer = encryptedBuffer + streamSizes.cbHeader + plainSize;
        buffers[2].cbBuffer = streamSizes.cbTrailer;

        buffers[3].BufferType = SECBUFFER_EMPTY;
        buffers[3].pvBuffer = nullptr;
        buffers[3].cbBuffer = 0;

        SecBufferDesc bufferDesc;
        bufferDesc.cBuffers = 4;
        bufferDesc.pBuffers = buffers;
        bufferDesc.ulVersion = SECBUFFER_VERSION;

        if (const SECURITY_STATUS status = EncryptMessage(&ctxtHandle, 0, &bufferDesc, 0); status != SEC_E_OK)
        {
            lastStatus = status;
            return false;
        }

        encryptedSize = buffers[0].cbBuffer + buffers[1].cbBuffer + buffers[2].cbBuffer;
        return true;
    }

    bool TLSHelperBase::DecryptData(const char* encryptedData, const size_t encryptedSize, char* plainBuffer, size_t& plainSize)
    {
        if (not handshakeCompleted)
        {
            return false;
        }

        SecBufferDesc bufferDesc;
        SecBuffer buffers[2];

        buffers[0].BufferType = SECBUFFER_DATA;
        buffers[0].pvBuffer = reinterpret_cast<void*>(const_cast<char*>(encryptedData));
        buffers[0].cbBuffer = static_cast<unsigned long>(encryptedSize);

        buffers[1].BufferType = SECBUFFER_EMPTY;
        buffers[1].pvBuffer = nullptr;
        buffers[1].cbBuffer = 0;

        bufferDesc.cBuffers = 2;
        bufferDesc.pBuffers = buffers;
        bufferDesc.ulVersion = SECBUFFER_VERSION;

        if (const SECURITY_STATUS status = DecryptMessage(&ctxtHandle, &bufferDesc, 0, nullptr); status != SEC_E_OK && status != SEC_I_RENEGOTIATE)
        {
            return false;
        }

        const SecBuffer* dataBuf = nullptr;
        for (const auto& buffer : buffers)
        {
            if (buffer.BufferType == SECBUFFER_DATA)
            {
                dataBuf = &buffer;
                break;
            }
        }

        if (not dataBuf)
        {
            return false;
        }

        plainSize = dataBuf->cbBuffer;
        memcpy(plainBuffer, dataBuf->pvBuffer, plainSize);

        return true;
    }

    TlsDecryptResult TLSHelperBase::DecryptDataStream(
        std::vector<char>& encryptedStream,
        char* plainBuffer,
        size_t& plainSize)
    {
        plainSize = 0;
        if (not handshakeCompleted)
        {
            lastStatus = SEC_E_INVALID_HANDLE;
            return TlsDecryptResult::Error;
        }

        while (not encryptedStream.empty())
        {
            SecBuffer buffers[4];
            buffers[0].BufferType = SECBUFFER_DATA;
            buffers[0].pvBuffer = encryptedStream.data();
            buffers[0].cbBuffer = static_cast<unsigned long>(encryptedStream.size());

            buffers[1].BufferType = SECBUFFER_EMPTY;
            buffers[2].BufferType = SECBUFFER_EMPTY;
            buffers[3].BufferType = SECBUFFER_EMPTY;

            SecBufferDesc bufferDesc;
            bufferDesc.cBuffers = 4;
            bufferDesc.pBuffers = buffers;
            bufferDesc.ulVersion = SECBUFFER_VERSION;

            const SECURITY_STATUS status = DecryptMessage(&ctxtHandle, &bufferDesc, 0, nullptr);
            if (status == SEC_E_INCOMPLETE_MESSAGE)
            {
                return TlsDecryptResult::None;
            }

            if (status == SEC_I_CONTEXT_EXPIRED)
            {
                encryptedStream.clear();
                return TlsDecryptResult::CloseNotify;
            }

            if (status != SEC_E_OK)
            {
                lastStatus = status;
                return TlsDecryptResult::Error;
            }

            const SecBuffer* dataBuf = nullptr;
            const SecBuffer* extraBuf = nullptr;

            for (const auto& buffer : buffers)
            {
                if (buffer.BufferType == SECBUFFER_DATA && buffer.cbBuffer > 0)
                {
                    dataBuf = &buffer;
                }
                else if (buffer.BufferType == SECBUFFER_EXTRA)
                {
                    extraBuf = &buffer;
                }
            }

            if (dataBuf)
            {
                memcpy(plainBuffer + plainSize, dataBuf->pvBuffer, dataBuf->cbBuffer);
                plainSize += dataBuf->cbBuffer;
            }

            if (extraBuf)
            {
                std::vector newStream(
                    static_cast<char*>(extraBuf->pvBuffer),
                    static_cast<char*>(extraBuf->pvBuffer) + extraBuf->cbBuffer);

                encryptedStream.swap(newStream);
            }
            else
            {
                encryptedStream.clear();
                break;
            }
        }

        return plainSize > 0 ? TlsDecryptResult::PlainData : TlsDecryptResult::None;
    }

    bool TLSHelperBase::EncryptCloseNotify(char* buffer, const size_t bufferSize, size_t& encryptedSize)
    {
        encryptedSize = 0;

        DWORD shutdownToken = SCHANNEL_SHUTDOWN;
        SecBuffer controlBuffer;
        controlBuffer.BufferType = SECBUFFER_TOKEN;
        controlBuffer.cbBuffer = sizeof(shutdownToken);
        controlBuffer.pvBuffer = &shutdownToken;

        SecBufferDesc controlDesc;
        controlDesc.ulVersion = SECBUFFER_VERSION;
        controlDesc.cBuffers = 1;
        controlDesc.pBuffers = &controlBuffer;

        if (const SECURITY_STATUS status = ApplyControlToken(&ctxtHandle, &controlDesc); status != SEC_E_OK)
        {
            lastStatus = status;
            return false;
        }

        SecBuffer buffers[1];
        buffers[0].BufferType = SECBUFFER_TOKEN;
        buffers[0].cbBuffer = static_cast<ULONG>(bufferSize);
        buffers[0].pvBuffer = buffer;

        SecBufferDesc desc;
        desc.ulVersion = SECBUFFER_VERSION;
        desc.cBuffers = 1;
        desc.pBuffers = buffers;

        if (const SECURITY_STATUS status = EncryptMessage(&ctxtHandle, 0, &desc, 0); status != SEC_E_OK)
        {
            lastStatus = status;
            return false;
        }

        encryptedSize = buffers[0].cbBuffer;
        return true;
    }

    bool TLSHelperBase::SendHandshakeToken(const SOCKET socket, SecBuffer& tokenBuffer, int& outSocketError)
    {
        outSocketError = 0;
        ContextBufferGuard bufferGuard(tokenBuffer);
        if (tokenBuffer.cbBuffer == 0 || tokenBuffer.pvBuffer == nullptr)
        {
            return true;
        }

        if (handshakeTraceEnabled && !handshakeResult.sentBytes && !handshakeResult.receivedBytes)
            handshakeResult.clientHelloTag = ClientHelloTag(static_cast<const char*>(tokenBuffer.pvBuffer), tokenBuffer.cbBuffer);
        int totalSent = 0;
        const int sendSize = static_cast<int>(tokenBuffer.cbBuffer);
        while (totalSent < sendSize)
        {
            if (!ApplyRemainingTimeout(socket)) { outSocketError = WSAGetLastError(); return false; }
            ++handshakeResult.sendCalls;
            const int sent = send(
                socket,
                static_cast<const char*>(tokenBuffer.pvBuffer) + totalSent,
                sendSize - totalSent,
                0);
            if (sent <= 0)
            {
                // Capture before ContextBufferGuard releases Schannel's output token.
                if (sent == SOCKET_ERROR) outSocketError = WSAGetLastError();
                return false;
            }

            if (handshakeTraceEnabled && !handshakeResult.sentBytes) handshakeResult.firstSendUtcMs = HandshakeUtcMs();
            handshakeResult.sentBytes += static_cast<std::uint64_t>(sent);
            totalSent += sent;
        }

        return true;
    }

    bool TLSHelperBase::ReceiveHandshakeData(const SOCKET socket, std::vector<char>& recvBuffer, int& outSocketError)
    {
        outSocketError = 0;
        char tempBuffer[HANDSHAKE_BUFFER_SIZE];
        if (!ApplyRemainingTimeout(socket)) { outSocketError = WSAGetLastError(); return false; }
        ++handshakeResult.receiveCalls;
        const int received = recv(socket, tempBuffer, sizeof(tempBuffer), 0);
        if (received <= 0)
        {
            if (received == SOCKET_ERROR) outSocketError = WSAGetLastError();
            return false;
        }

        if (handshakeTraceEnabled && !handshakeResult.receivedBytes) handshakeResult.firstReceiveUtcMs = HandshakeUtcMs();
        handshakeResult.receivedBytes += static_cast<std::uint64_t>(received);
        recvBuffer.insert(recvBuffer.end(), tempBuffer, tempBuffer + received);
        if (handshakeTraceEnabled && !handshakeResult.sentBytes && !handshakeResult.clientHelloTag)
            handshakeResult.clientHelloTag = ClientHelloTag(recvBuffer.data(), recvBuffer.size());
        return true;
    }

    void TLSHelperBase::PreserveExtraHandshakeData(std::vector<char>& recvBuffer, const SecBuffer& extraBuffer)
    {
        if (extraBuffer.BufferType != SECBUFFER_EXTRA || extraBuffer.cbBuffer == 0
            || extraBuffer.cbBuffer > recvBuffer.size())
        {
            recvBuffer.clear();
            return;
        }

        // EXTRA identifies the unconsumed tail of this receive buffer.
        std::vector<char> extraData(recvBuffer.end() - extraBuffer.cbBuffer, recvBuffer.end());
        recvBuffer = std::move(extraData);
    }

    bool TLSHelperBase::FinalizeHandshake()
    {
        lastStatus = QueryContextAttributes(&ctxtHandle, SECPKG_ATTR_STREAM_SIZES, &streamSizes);
        if (lastStatus != SEC_E_OK)
        {
            DeleteSecurityContext(&ctxtHandle);
            ZeroMemory(&ctxtHandle, sizeof(ctxtHandle));
            return false;
        }

        handshakeCompleted = true;
        return true;
    }
}
