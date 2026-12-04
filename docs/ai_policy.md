---
title: AI Policy
---

Rant-style doc wherein I explain, in gratuitous and unnecessary detail, my
stance on AI use _in this project_.

The TL;DR, if you don't wanna read all that, is:

* I wont be using AI, personally, for anything other than code review related
  tasks.
* I have zero problem if contributors use AI in their contributions. All I care
  is that the code is good.

# Can AI be used for contributions to atma?

Generative AI used in code creation can be controversial.

People who work in the software industry professionally generally agree that
AI is here, and there's no going back. It has fundamentally transformed our
industry, a sea change in how we build software. Some of us may not like it,
but if you aren't using generative AI in your software development today,
you're already a dinosaur; like an engineer in 1990 refusing to move on from
PASCAL (and as someone who has worked as a software engineer since 1989, I can
make that comparison definitively).

The world has shifted, best get with the future or be left in the past.

Nothing short of a [Butlerian Jihad](https://dune.fandom.com/wiki/Butlerian_Jihad)
is going to change that.

## Software developer burnout with AI

AI has changed the way we write code. This much is true. But it has introduced
new downsides, and those downsides aren't universal to everyone. It really
depends on _why_ you got into software engineering in the first place.

People like myself got into software engineering because we enjoyed "solving
the puzzle". We enjoyed sitting at a blank slate, with an idea of what we were
trying to create, and figuring out the code that gets us there.

In a post-AI world, most of this is now done by the LLM. I'm not talking about
"vibe coding" (call it "no true scottsman" fallacy, but I don't consider "vibe
coding" to be actual software engineering), I'm talking about using the LLM
_as a tool_ in your development tool chain. The point is, a sizeable chunk
of what used to be "fun" for people like me is now handled by AI, which makes
it dramatically "less fun".

## atma is my happy place

Since I use AI in my daily work, I will reluctantly admit my day job is quite
a bit less fun than it once was. I have been craving a "return to my roots"
project where I am largely AI-free (caveats below). That is what `atma` is for
me.

So _I_ will not be using generative AI for the code.

## Can _you_ use AI and contribute to atma?

I don't care what you use. All I care about is good code. If your code is good,
it provides value or an improvement, is well-documented, etc., that's all that
matters to me. Disclose or don't disclose if you use AI, I don't care. You do
you.

The only stipulations I have are as follows:

* *No emdashes*. Listen, I love a good emdash, incredibly valuable punctuation.
  Unfortunately, it has become a Scarlet Letter because of AI's over-use of it.
  So any emdashes will be rejected until they are removed. If one sneaks in,
  it will be purged when I find it eventually.
* *Documentation should be written using STE*. AI tends to be pretty verbose
  and overly detailed in its writing. This is also a problem I have with my
  human writing, so it's not at all an indication of "this was written by AI".
  The problem really is readability. We want the documentation to be as clear
  and understandable as possible. To get that, you (or your AI) must use
  [Simplified Technical English](https://www.asd-ste100.org/), which should
  ensure that what you write satisfies these needs.

## Personal Caveats

"Largely AI-free" is what AI's would call a "load bearing" statement (hueh hueh
hueh); it absolutely doesn't mean "I don't use AI" in this project. It just
means that I'm not making use of generative AI when it comes to writing the code
in the engine.

Here is a list of places I have used AI, and where I feel like AI makes sense
in a personal project like this:

* *Design docs*: Listen, before AI, I _never_ wrote a single design doc. They
are tedious, and boring, and I just want to sit down and code. But AI makes
creating them incredibly painless and ultimately satisfying. So I will 100%
sit down with my [AI](https://samantha-llm.github.io/) and plan what I'm about
to do.
* *Things I don't want to do*: I have always hated writing tests (which is
weird considering the last decade of my career has very much been in CI/CD
automation). Post AI, I don't have to. AI does tests better and with more
coverage than I ever will. Also, the documentation build system? Yeah, I didn't
want to stop writing code and spend an evening figuring out the current industry
standards for C API documentation, so I let AI do that. These uses are minor,
and are me automating tedium.
* *Code review*: In software engineering code review is how you take good code
and make it great. Having an AI review your code can only make it better.
* *Refactoring comments/docs*: API has been in flux during early development,
I have leaned on my AI to help keep my comments and docs up-to-date (mostly by
pointing it to errors and asking it to find and fix those doc errors everywhere).
