# mod_deepgram_transcribe

A Freeswitch module that generates real-time transcriptions on a Freeswitch channel by using Deepgram's streaming transcription API

## API

### Commands
The freeswitch module exposes the following API commands:

```
uuid_deepgram_transcribe <uuid> start <lang-code> [interim] [stereo|mono] [bugname]
```
Attaches media bug to channel and performs streaming recognize request.
- `uuid` - unique identifier of Freeswitch channel
- `lang-code` - a valid Deepgram [language code](https://developers.deepgram.com/documentation/features/language/) that is supported for streaming transcription
- `interim` - If the 'interim' keyword is present then both interim and final transcription results will be returned; otherwise only final transcriptions will be returned
- `stereo` - If the 'stereo' keyword is present, both caller and callee audio are captured as a two-channel (stereo) stream; otherwise only the caller's audio is captured
- `bugname` - optional name carried on the `media-bugname` event header. Note the module attaches a single bug under a fixed internal name: only one transcription per channel, and `stop` stops it regardless of the name given here.

The option keywords may be given in any order.

```
uuid_deepgram_transcribe <uuid> stop
```
Stop transcription on the channel.

### Channel Variables

| variable | Description |
| --- | ----------- |
| DEEPGRAM_API_KEY | Deepgram API key used to authenticate |
| DEEPGRAM_SPEECH_TIER | https://developers.deepgram.com/documentation/features/tier/ |
| DEEPGRAM_SPEECH_CUSTOM_MODEL | custom model id |
| DEEPGRAM_SPEECH_MODEL | https://developers.deepgram.com/documentation/features/model/ |
| DEEPGRAM_SPEECH_MODEL_VERSION | https://developers.deepgram.com/documentation/features/version/ |
| DEEPGRAM_SPEECH_ENABLE_SMART_FORMAT | if set, applies [smart formatting](https://developers.deepgram.com/documentation/features/smart-format/) to transcripts (also enables no_delay) |
| DEEPGRAM_SPEECH_ENABLE_AUTOMATIC_PUNCTUATION | https://developers.deepgram.com/documentation/features/punctuate/ |
| DEEPGRAM_SPEECH_PROFANITY_FILTER | https://developers.deepgram.com/documentation/features/profanity-filter/ |
| DEEPGRAM_SPEECH_REDACT | https://developers.deepgram.com/documentation/features/redact/ |
| DEEPGRAM_SPEECH_DIARIZE | https://developers.deepgram.com/documentation/features/diarize/  |
| DEEPGRAM_SPEECH_DIARIZE_VERSION |  https://developers.deepgram.com/documentation/features/diarize/  |
| DEEPGRAM_SPEECH_NER | https://developers.deepgram.com/documentation/features/named-entity-recognition/ |
| DEEPGRAM_SPEECH_ALTERNATIVES | number of alternative hypotheses to return (default: 1) |
| DEEPGRAM_SPEECH_NUMERALS | https://developers.deepgram.com/documentation/features/numerals/ |
| DEEPGRAM_SPEECH_SEARCH | https://developers.deepgram.com/documentation/features/search/ |
| DEEPGRAM_SPEECH_KEYWORDS | https://developers.deepgram.com/documentation/features/keywords/ |
| DEEPGRAM_SPEECH_KEYTERMS | comma-separated [key terms](https://developers.deepgram.com/docs/keyterm) (nova-3 and Flux) |
| DEEPGRAM_SPEECH_REPLACE | https://developers.deepgram.com/documentation/features/replace/  |
| DEEPGRAM_SPEECH_TAG | https://developers.deepgram.com/documentation/features/tag/ |
| DEEPGRAM_SPEECH_ENDPOINTING  | https://developers.deepgram.com/documentation/features/endpointing/ |
| DEEPGRAM_SPEECH_VAD_TURNOFF | https://developers.deepgram.com/documentation/features/voice-activity-detection/ |

#### Flux models

A `DEEPGRAM_SPEECH_MODEL` of `flux-general-en` or `flux-general-multi` (or a
pinned version such as `flux-general-en-v1.5`) is served by [`/v2/listen`](https://developers.deepgram.com/reference/speech-to-text/listen-flux).
It reads these variables and no others, because v2 refuses a parameter it does
not know:

| variable | Description |
| --- | ----------- |
| DEEPGRAM_SPEECH_EOT_THRESHOLD | confidence that ends a turn, 0.5 to 1.0 (Deepgram's default is 0.7) |
| DEEPGRAM_SPEECH_EAGER_EOT_THRESHOLD | confidence for an early end of turn, 0.3 to 0.9 and not above the one before; setting it enables `EagerEndOfTurn` and `TurnResumed` |
| DEEPGRAM_SPEECH_EOT_TIMEOUT_MS | silence that ends a turn whatever the confidence, 500 to 60000 (default 5000) |
| DEEPGRAM_SPEECH_PROFANITY_FILTER, DEEPGRAM_SPEECH_NUMERALS | as above |
| DEEPGRAM_SPEECH_KEYTERMS | comma-separated key terms |
| DEEPGRAM_SPEECH_LANGUAGE_HINTS | comma-separated languages, `flux-general-multi` only |
| DEEPGRAM_SPEECH_REDACT | `numbers` or `aggressive_numbers`; Deepgram refuses the connection for any other value |
| DEEPGRAM_SPEECH_TAG | as above |

The command still requires `lang-code`, but it is not sent: the model sets the
language. Flux is mono only. `stereo`, a value outside the ranges above, or a
request over 4095 characters fails the start command, with the reason in the
FreeSWITCH log. Audio is sent in 80 ms chunks, as Deepgram recommends for Flux.

Results arrive on `deepgram_transcribe::transcription` as Deepgram's `TurnInfo`
messages: `transcript` is the whole turn so far, and `event` is one of:

| `event` | meaning |
| --- | --- |
| `StartOfTurn` | the caller began speaking; use it for barge-in |
| `Update` | the transcript so far. Delivered with or without `interim`, unless it is empty |
| `EagerEndOfTurn` | the caller has probably finished |
| `TurnResumed` | the caller went on after an `EagerEndOfTurn`; discard any prepared reply |
| `EndOfTurn` | the turn is over and `transcript` is final |

`Connected`, `Warning` and `Error` messages arrive on the same event, so check
`type` before reading `transcript`.

**A stop or hangup in the middle of a turn does not produce an `EndOfTurn`.**
Deepgram does not finalize an open turn when the stream closes, and the module
does not deliver what arrives after the stop. Keep the latest `Update` if you
need those last words.


### Events
`deepgram_transcribe::transcription` - returns an interim or final transcription.  The event contains a JSON body describing the transcription result:
```js
{
	"channel_index": [0, 1],
	"duration": 4.59,
	"start": 0.0,
	"is_final": true,
	"speech_final": true,
	"channel": {
		"alternatives": [{
			"transcript": "hello hello hello",
			"confidence": 0.98583984,
			"words": [{
				"word": "hello",
				"start": 3.0865219,
				"end": 3.206,
				"confidence": 0.99902344
			}, {
				"word": "hello",
				"start": 3.5644348,
				"end": 3.644087,
				"confidence": 0.9741211
			}, {
				"word": "hello",
				"start": 4.042348,
				"end": 4.3609567,
				"confidence": 0.98583984
			}]
		}]
	},
	"metadata": {
		"request_id": "37835678-5d3b-4c77-910e-f8914c882cec",
		"model_info": {
			"name": "conversationalai",
			"version": "2021-11-10.1",
			"tier": "base"
		},
		"model_uuid": "6b28e919-8427-4f32-9847-492e2efd7daf"
	}
}
```

## Usage
When using [drachtio-fsrmf](https://www.npmjs.com/package/drachtio-fsmrf), you can access this API command via the api method on the 'endpoint' object.
```js
ep.api('uuid_deepgram_transcribe', `${ep.uuid} start en-US interim`);  
```

