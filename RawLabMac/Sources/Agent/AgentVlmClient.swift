import Foundation

public struct AgentVlmPlannerResponse: Equatable, Sendable {
    public var stepSummary: String
    public var reasoning: String
    public var mode: String
    public var changes: [String: JSONValue]
    public var done: Bool
    public var confirmLargeJump: Bool

    public init(
        stepSummary: String = "",
        reasoning: String = "",
        mode: String = "diff",
        changes: [String: JSONValue] = [:],
        done: Bool = true,
        confirmLargeJump: Bool = false
    ) {
        self.stepSummary = stepSummary
        self.reasoning = reasoning
        self.mode = mode
        self.changes = changes
        self.done = done
        self.confirmLargeJump = confirmLargeJump
    }

    public static func parse(fromContent text: String) throws -> AgentVlmPlannerResponse {
        let stripped = stripMarkdownFences(stripThinkingBlocks(text)).trimmingCharacters(in: .whitespacesAndNewlines)
        let candidate = extractJSONObject(from: stripped) ?? stripped
        guard let data = candidate.data(using: .utf8),
              let raw = try? JSONSerialization.jsonObject(with: data) as? [String: Any] else {
            throw AgentVlmClientError.malformedResponse("Model output is not a valid JSON object")
        }
        return fromDictionary(raw)
    }

    public static func stripThinkingBlocks(_ raw: String) -> String {
        guard let regex = try? NSRegularExpression(
            pattern: "<think\\b[^>]*>.*?</think>",
            options: [.caseInsensitive, .dotMatchesLineSeparators]
        ) else {
            return raw
        }
        let range = NSRange(raw.startIndex..<raw.endIndex, in: raw)
        return regex.stringByReplacingMatches(in: raw, options: [], range: range, withTemplate: "")
            .trimmingCharacters(in: .whitespacesAndNewlines)
    }

    private static func extractJSONObject(from text: String) -> String? {
        if let data = text.data(using: .utf8),
           (try? JSONSerialization.jsonObject(with: data)) is [String: Any] {
            return text
        }
        guard let start = text.firstIndex(of: "{"),
              let end = text.lastIndex(of: "}"),
              end > start else {
            return nil
        }
        return String(text[start...end])
    }

    public static func fromDictionary(_ raw: [String: Any]) -> AgentVlmPlannerResponse {
        let stepSummary = (raw["step_summary"] as? String) ?? (raw["rationale"] as? String) ?? ""
        let reasoning = (raw["reasoning"] as? String) ?? ""
        let mode = (raw["mode"] as? String) ?? "diff"
        let done = (raw["done"] as? Bool) ?? true
        let confirmLargeJump = (raw["confirm_large_jump"] as? Bool) ?? false
        let rawChanges = (raw["changes"] as? [String: Any]) ?? [:]
        var typedChanges: [String: JSONValue] = [:]
        for (k, v) in rawChanges {
            if let jv = JSONValue.from(foundation: v) {
                typedChanges[k] = jv
            }
        }
        return AgentVlmPlannerResponse(
            stepSummary: stepSummary,
            reasoning: reasoning,
            mode: mode,
            changes: typedChanges,
            done: done,
            confirmLargeJump: confirmLargeJump
        )
    }

    private static func stripMarkdownFences(_ raw: String) -> String {
        var s = raw.trimmingCharacters(in: .whitespacesAndNewlines)
        if s.hasPrefix("```") {
            if let firstNewline = s.firstIndex(of: "\n") {
                s = String(s[s.index(after: firstNewline)...])
            }
            if s.hasSuffix("```") {
                s = String(s.dropLast(3))
            }
        }
        return s
    }
}

public enum AgentVlmClientError: Error, LocalizedError, Equatable, Sendable {
    case offlineBlocked(String)
    case cloudConsentRequired
    case missingAPIKey
    case invalidEndpoint(String)
    case networkFailure(String)
    case httpError(Int, String)
    case malformedResponse(String)

    public var errorDescription: String? {
        switch self {
        case .offlineBlocked(let msg): return msg
        case .cloudConsentRequired: return "Cloud VLM upload consent is required before sending preview images."
        case .missingAPIKey: return "API key is missing from macOS Keychain."
        case .invalidEndpoint(let msg): return msg
        case .networkFailure(let msg): return msg
        case .httpError(let status, let msg): return "HTTP \(status): \(msg)"
        case .malformedResponse(let msg): return msg
        }
    }
}

public struct AgentVlmTurnInput: Sendable {
    public let systemPrompt: String
    public let telemetryJSON: String
    public let previewJPEGBase64: String?

    public init(systemPrompt: String, telemetryJSON: String, previewJPEGBase64: String?) {
        self.systemPrompt = systemPrompt
        self.telemetryJSON = telemetryJSON
        self.previewJPEGBase64 = previewJPEGBase64
    }
}

public protocol AgentVlmClientProtocol: Sendable {
    func planNextStep(input: AgentVlmTurnInput) async throws -> AgentVlmPlannerResponse
}

public final class HttpAgentVlmClient: AgentVlmClientProtocol, @unchecked Sendable {
    public let config: AgentVlmProviderConfig
    private let apiKey: String?
    private let session: URLSession
    private let timeoutSeconds: TimeInterval

    public init(
        config: AgentVlmProviderConfig,
        apiKey: String?,
        session: URLSession? = nil,
        timeoutSeconds: TimeInterval = 45.0
    ) {
        self.config = config
        self.apiKey = apiKey
        self.timeoutSeconds = timeoutSeconds
        if let session {
            self.session = session
        } else {
            let conf = URLSessionConfiguration.ephemeral
            conf.timeoutIntervalForRequest = timeoutSeconds
            conf.timeoutIntervalForResource = timeoutSeconds
            self.session = URLSession(configuration: conf)
        }
    }

    public func validatePreconditions(willUploadImage: Bool) throws {
        guard let url = URL(string: config.endpointURL),
              let scheme = url.scheme?.lowercased(),
              scheme == "http" || scheme == "https",
              url.host != nil else {
            throw AgentVlmClientError.invalidEndpoint("Invalid VLM endpoint URL: \(config.endpointURL)")
        }

        if config.providerKind == .localVLM && !config.isEndpointLoopback {
            throw AgentVlmClientError.offlineBlocked(
                "Local VLM provider requires a loopback endpoint (127.0.0.1, localhost, or ::1)."
            )
        }

        if config.offlineOnly && !config.isEndpointLoopback {
            throw AgentVlmClientError.offlineBlocked(
                "Offline-only mode blocks outbound requests to non-loopback endpoint \(url.host ?? "")."
            )
        }

        if config.providerKind.isCloud {
            if willUploadImage && !config.cloudUploadConsentGranted {
                throw AgentVlmClientError.cloudConsentRequired
            }
            if (apiKey ?? "").trimmingCharacters(in: .whitespacesAndNewlines).isEmpty {
                throw AgentVlmClientError.missingAPIKey
            }
        }
    }

    public static func normalizeOpenAIChatURL(_ endpoint: String) -> String {
        let trimmed = endpoint.trimmingCharacters(in: .whitespacesAndNewlines)
        guard var components = URLComponents(string: trimmed) else {
            return trimmed
        }
        var path = components.path
        while path.count > 1 && path.hasSuffix("/") {
            path.removeLast()
        }
        if path == "/" {
            path = ""
        }
        if path.isEmpty {
            path = "/v1/chat/completions"
        } else if !path.lowercased().hasSuffix("/chat/completions") {
            path += "/chat/completions"
        }
        components.path = path
        return components.string ?? trimmed
    }

    public static func isReasoningOpenAIModel(_ model: String) -> Bool {
        let lower = model.trimmingCharacters(in: .whitespacesAndNewlines).lowercased()
        return lower.contains("deepseek-reasoner") || lower.contains("deepseek-r1")
    }

    public static func isTextOnlyImageRejection(statusCode: Int, body: String) -> Bool {
        guard statusCode == 400 || statusCode == 422 else { return false }
        let lower = body.lowercased()
        return lower.contains("image_url")
            || lower.contains("multimodal")
            || lower.contains("vision")
            || lower.contains("expected a string")
            || lower.contains("image input")
    }

    public func planNextStep(input: AgentVlmTurnInput) async throws -> AgentVlmPlannerResponse {
        try validatePreconditions(willUploadImage: input.previewJPEGBase64 != nil)
        let extraSecrets = apiKey.map { [$0] } ?? []
        let canRetryTextOnly = (config.providerKind == .openAICompatible || config.providerKind == .localVLM)
            && input.previewJPEGBase64 != nil
        var forceTextOnly = false

        let data: Data
        let http: HTTPURLResponse
        while true {
            let request = try buildURLRequest(for: input, forceTextOnly: forceTextOnly)
            let response: URLResponse
            let bodyData: Data
            do {
                (bodyData, response) = try await session.data(for: request)
            } catch {
                throw AgentVlmClientError.networkFailure(
                    AgentSecretRedactor.redact(error.localizedDescription, extraSecrets: extraSecrets)
                )
            }

            guard let httpResp = response as? HTTPURLResponse else {
                throw AgentVlmClientError.networkFailure("Non-HTTP response received")
            }
            if (200...299).contains(httpResp.statusCode) {
                data = bodyData
                http = httpResp
                break
            }
            let errBody = String(data: bodyData, encoding: .utf8) ?? ""
            if canRetryTextOnly && !forceTextOnly && Self.isTextOnlyImageRejection(statusCode: httpResp.statusCode, body: errBody) {
                forceTextOnly = true
                continue
            }
            throw AgentVlmClientError.httpError(
                httpResp.statusCode,
                AgentSecretRedactor.redact(String(errBody.prefix(400)), extraSecrets: extraSecrets)
            )
        }
        _ = http

        do {
            let (text, reasoningContent) = try extractAssistantPayload(from: data, provider: config.providerKind)
            var parsed = try AgentVlmPlannerResponse.parse(fromContent: text)
            if parsed.reasoning.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty,
               let reasoningContent {
                let cleanReasoning = reasoningContent.trimmingCharacters(in: .whitespacesAndNewlines)
                if !cleanReasoning.isEmpty {
                    parsed.reasoning = String(cleanReasoning.prefix(240))
                }
            }
            return parsed
        } catch let err as AgentVlmClientError {
            throw err
        } catch {
            throw AgentVlmClientError.malformedResponse(
                AgentSecretRedactor.redact(error.localizedDescription, extraSecrets: extraSecrets)
            )
        }
    }

    public func buildURLRequest(for input: AgentVlmTurnInput, forceTextOnly: Bool = false) throws -> URLRequest {
        let base = config.endpointURL.trimmingCharacters(in: CharacterSet(charactersIn: "/"))
        let url: URL
        let headers: [String: String]
        let payload: [String: Any]

        switch config.providerKind {
        case .localVLM, .openAICompatible:
            let normalized = Self.normalizeOpenAIChatURL(config.endpointURL)
            guard let built = URL(string: normalized) else {
                throw AgentVlmClientError.invalidEndpoint("Invalid chat/completions URL")
            }
            url = built
            var h = ["Content-Type": "application/json"]
            if let apiKey, !apiKey.isEmpty {
                h["Authorization"] = "Bearer \(apiKey)"
            }
            headers = h
            let userContent: Any
            if !forceTextOnly, let b64 = input.previewJPEGBase64 {
                userContent = [
                    ["type": "text", "text": input.telemetryJSON],
                    ["type": "image_url", "image_url": ["url": "data:image/jpeg;base64,\(b64)"]],
                ]
            } else {
                userContent = input.telemetryJSON
            }
            var body: [String: Any] = [
                "model": config.model,
                "messages": [
                    ["role": "system", "content": input.systemPrompt],
                    ["role": "user", "content": userContent],
                ],
            ]
            if !Self.isReasoningOpenAIModel(config.model) {
                body["temperature"] = 0.1
                body["response_format"] = ["type": "json_object"]
            }
            payload = body

        case .anthropic:
            guard let built = URL(string: "\(base)/messages") else {
                throw AgentVlmClientError.invalidEndpoint("Invalid Anthropic messages URL")
            }
            url = built
            headers = [
                "Content-Type": "application/json",
                "x-api-key": apiKey ?? "",
                "anthropic-version": "2023-06-01",
            ]
            var content: [[String: Any]] = []
            if let b64 = input.previewJPEGBase64 {
                content.append([
                    "type": "image",
                    "source": [
                        "type": "base64",
                        "media_type": "image/jpeg",
                        "data": b64,
                    ],
                ])
            }
            content.append(["type": "text", "text": input.telemetryJSON])
            payload = [
                "model": config.model,
                "max_tokens": 1024,
                "temperature": 0.1,
                "system": input.systemPrompt,
                "messages": [
                    ["role": "user", "content": content]
                ],
            ]

        case .gemini:
            let modelID = config.model.hasPrefix("models/") ? String(config.model.dropFirst(7)) : config.model
            guard let built = URL(string: "\(base)/models/\(modelID):generateContent") else {
                throw AgentVlmClientError.invalidEndpoint("Invalid Gemini generateContent URL")
            }
            url = built
            headers = [
                "Content-Type": "application/json",
                "x-goog-api-key": apiKey ?? "",
            ]
            var parts: [[String: Any]] = [["text": input.telemetryJSON]]
            if let b64 = input.previewJPEGBase64 {
                parts.append([
                    "inline_data": [
                        "mime_type": "image/jpeg",
                        "data": b64,
                    ]
                ])
            }
            payload = [
                "system_instruction": [
                    "parts": [["text": input.systemPrompt]]
                ],
                "contents": [
                    ["role": "user", "parts": parts]
                ],
                "generationConfig": [
                    "temperature": 0.1,
                    "responseMimeType": "application/json",
                ],
            ]
        }

        var req = URLRequest(url: url, timeoutInterval: timeoutSeconds)
        req.httpMethod = "POST"
        for (k, v) in headers {
            req.setValue(v, forHTTPHeaderField: k)
        }
        req.httpBody = try JSONSerialization.data(withJSONObject: payload, options: [])
        return req
    }

    private func extractAssistantPayload(from data: Data, provider: AgentVlmProviderKind) throws -> (String, String?) {
        guard let root = try JSONSerialization.jsonObject(with: data) as? [String: Any] else {
            throw AgentVlmClientError.malformedResponse("Response body is not a JSON object")
        }
        switch provider {
        case .localVLM, .openAICompatible:
            guard let choices = root["choices"] as? [[String: Any]],
                  let first = choices.first,
                  let message = first["message"] as? [String: Any] else {
                throw AgentVlmClientError.malformedResponse("Missing OpenAI choices[0].message")
            }
            let reasoningContent = message["reasoning_content"] as? String
            if let content = message["content"] as? String {
                return (content, reasoningContent)
            }
            if let parts = message["content"] as? [[String: Any]],
               let text = parts.compactMap({ $0["text"] as? String }).first {
                return (text, reasoningContent)
            }
            throw AgentVlmClientError.malformedResponse("Empty assistant content in OpenAI response")

        case .anthropic:
            guard let content = root["content"] as? [[String: Any]],
                  let text = content.first(where: { ($0["type"] as? String) == "text" })?["text"] as? String else {
                throw AgentVlmClientError.malformedResponse("Missing Anthropic text block")
            }
            return (text, nil)

        case .gemini:
            guard let candidates = root["candidates"] as? [[String: Any]],
                  let first = candidates.first,
                  let content = first["content"] as? [String: Any],
                  let parts = content["parts"] as? [[String: Any]],
                  let text = parts.compactMap({ $0["text"] as? String }).first else {
                throw AgentVlmClientError.malformedResponse("Missing Gemini candidates[0].content.parts[0].text")
            }
            return (text, nil)
        }
    }
}

public final class MockScriptedVlmClient: AgentVlmClientProtocol, @unchecked Sendable {
    private let lock = NSLock()
    private let turns: [AgentVlmPlannerResponse]
    private var cursor = 0
    public private(set) var receivedInputs: [AgentVlmTurnInput] = []

    public init(turns: [AgentVlmPlannerResponse]) {
        self.turns = turns
    }

    private func nextScriptedTurn(for input: AgentVlmTurnInput) -> AgentVlmPlannerResponse {
        lock.lock()
        defer { lock.unlock() }
        receivedInputs.append(input)
        let idx = cursor
        cursor += 1
        guard idx < turns.count else {
            return AgentVlmPlannerResponse(stepSummary: "Done", changes: [:], done: true)
        }
        return turns[idx]
    }

    public func planNextStep(input: AgentVlmTurnInput) async throws -> AgentVlmPlannerResponse {
        nextScriptedTurn(for: input)
    }
}
