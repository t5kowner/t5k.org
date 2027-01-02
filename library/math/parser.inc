<?php

namespace Math;

use Exception;

//callers might want to catch Throwable.
//Custom messages use Exception, but some internal GMP errors use Error (ex: negative exponent)
function getDecimalExpansion(string $desc, ?float &$log10 = null): string
{
    if (preg_match('/[A-Za-z#!\[\]]/', $desc)) {
        //TODO finish rewriting parser...
        //a temp file is needed otherwise $desc can push this over the max length for a command
        $tmpFile = tempnam(sys_get_temp_dir(), 'parser_');
        file_put_contents($tmpFile, $desc);
        $output = shell_exec("/var/www/html/primes/support/math/parser -p " . escapeshellarg($tmpFile));
        unlink($tmpFile);
        $arr = explode(" ", $output);
        $log10 = $arr[1] / log(10);
        return $arr[0];
    }
    $res = getGmp($desc);
    $log10 = gmp_log10($res);
    return gmp_strval($res);
}

function gmp_log10(\GMP $n): float
{
    $str = gmp_strval($n);
    $digits = strlen($str);
    $lead = substr($str, 0, 50);  //50 is arbitrary. Just enough to be pretty accurate for DB storage in a double field
    $fraction = log10((float) $lead) - (strlen($lead) - 1);
    return $digits - 1 + $fraction;
}

function getGmp(string $desc): ?\GMP
{
    //0. pre-processing
    $desc = str_replace(' ', '', $desc);

    //0a. differentiate unary and binary "-" by turning negation into "@" as a placeholder.
    //Unary if right after "(", first in expression, or right after binary operator
    if ($desc[0] == "-") {
        $desc[0] = "@";
    }
    foreach (["(", "+", "-", "*", "/"] as $op) {
        $desc = str_replace($op . "-", $op . "@", $desc);
    }

    //1. get tokens
    //each token is either a number or operator
    $tokens = [];
    while (strlen($desc)) {
        //TODO iterate without changing input to better handle long inputs
        if (preg_match('/^([0-9]+)/', $desc, $matches)) {
            $tokens[] = gmp_init($matches[1], 10);
            $desc = substr($desc, strlen($matches[1]));
            continue;
        }
        //functions are just the function name, w/o paren
        if (preg_match('/^([[:alpha:]]+)/', $desc, $matches)) {
            $tokens[] = $matches[1];
            $desc = substr($desc, strlen($matches[1]));
            continue;
        }
        if (preg_match('/^([\(\)\[\]^*\/+\-,!#@])/', $desc, $matches)) {
            $tokens[] = $matches[1];
            $desc = substr($desc, strlen($matches[1]));
            continue;
        }
        //no match - weird operator or something
        return null;
    }

    //2. all the work in a separate function for recursion
    return processTokens($tokens);
}
class Operator
{
    public function __construct(readonly string $symbol, readonly \Closure $processor, readonly bool $isRightAssociative = false)
    {
    }
}

function updateTokens(array &$tokens, \GMP $newToken, int $keepFirst, int $trailingIndexKeep): void
{
    $tokens = array_merge(
        array_slice($tokens, 0, $keepFirst),
        [$newToken],
        array_slice($tokens, $trailingIndexKeep + 1)
    );
}

function updateTokensBinary(array &$tokens, \GMP $newToken, int $index): void
{
    updateTokens($tokens, $newToken, $index - 1, $index + 1);
}


/**
 * @throws Exception
 */
function handleParen(array &$tokens, int $index): void
{
    //find matching close paren
    $otherOpen = 0;
    $closeParenIndex = -1;
    for ($i = $index + 1; $i < sizeof($tokens); $i++) {
        if ($tokens[$i] === '(') {
            $otherOpen++;
        } elseif ($tokens[$i] === ')') {
            if (!$otherOpen) {
                $closeParenIndex = $i;
                break;
            }
            $otherOpen--;
        }
    }
    if ($closeParenIndex < $index) {
        throw new Exception("Mismatched parenthesis");
    }
    $isFunction = $index > 0 && preg_match('/^[[:alpha:]]/', $tokens[$index - 1]);
    $beginReplaceIndex = $isFunction ? $index - 1 : $index;
    $recurseTokens = array_slice($tokens, $index + 1, $closeParenIndex - $index - 1);
    $newToken = $isFunction ? handleFun($recurseTokens, $tokens[$index - 1]) : processTokens($recurseTokens);

    updateTokens($tokens, $newToken, $beginReplaceIndex, $closeParenIndex);
}

/**
 * @throws Exception
 */
function handleFun(array $tokens, string $fun): \GMP
{
    //get arguments
    $args = [];

    $parenDepth = 0;
    $argPart = [];
    foreach ($tokens as $token) {
        switch ($token) {
            case '(':
                $parenDepth++;
                $argPart[] = $token;
                break;
            case ')':
                $parenDepth--;
                $argPart[] = $token;
                break;
            case ',':
                if ($parenDepth == 0) {
                    $args[] = processTokens($argPart);
                    $argPart = [];
                } else {
                    $argPart[] = $token;
                }
                break;
            default:
                $argPart[] = $token;
        }
    }

    //now actually do math
    switch ($fun) {
        //TODO implement things
    }

    throw new Exception("Unknown function");
}

function handleMult(array &$tokens, int $index)
{
    updateTokensBinary($tokens, gmp_mul($tokens[$index - 1], $tokens[$index + 1]), $index);
}

function handleDiv(array &$tokens, int $index)
{
    $res = gmp_div_qr($tokens[$index - 1], $tokens[$index + 1]);
    if (gmp_cmp($res[1], 0) !== 0) {
        throw new Exception("Division has a remainder");  //TODO unless floored? https://t5k.org/primes/page.php?id=35097 is the only thing that cares about flooring
    }
    updateTokensBinary($tokens, $res[0], $index);
}

function validateGmpIntVal(\GMP $val): int
{
    if (gmp_cmp($val, PHP_INT_MAX) > 0) {
        throw new Exception("gmp_intval too large");
    }
    if (gmp_cmp($val, PHP_INT_MIN) < 0) {
        throw new Exception("gmp_intval too small");
    }
    return gmp_intval($val);
}

function handleExp(array &$tokens, int $index): void
{
    updateTokensBinary($tokens, gmp_pow($tokens[$index - 1], validateGmpIntVal($tokens[$index + 1])), $index);
}

function handleAdd(array &$tokens, int $index): void
{
    updateTokensBinary($tokens, gmp_add($tokens[$index - 1], $tokens[$index + 1]), $index);
}

function handleSub(array &$tokens, int $index): void
{
    updateTokensBinary($tokens, gmp_sub($tokens[$index - 1], $tokens[$index + 1]), $index);
}

function handleNeg(array &$tokens, int $index): void
{
    updateTokens($tokens, gmp_mul($tokens[$index + 1], "-1"), $index, $index + 1);
}

function processTokens(array $tokens): ?\GMP
{
    $operatorMap = [[new Operator('(', fn(&$tokens, $i)=>handleParen($tokens, $i))],
        [new Operator('^', fn(&$tokens, $i)=>handleExp($tokens, $i), true)],
        [new Operator('@', fn(&$tokens, $i)=>handleNeg($tokens, $i))],
        [new Operator("*", fn(&$tokens, $i)=>handleMult($tokens, $i)),
            new Operator("/", fn(&$tokens, $i)=>handleDiv($tokens, $i))],
        [new Operator("+", fn(&$tokens, $i)=>handleAdd($tokens, $i)),
            new Operator("-", fn(&$tokens, $i)=>handleSub($tokens, $i))]

    ];
    while (sizeof($tokens) >= 1) {
        //if all we have is 1 token, it should be a number
        if (sizeof($tokens) == 1) {
            if (is_string($tokens[0])) {
                return null;
            }
            return $tokens[0];
        }
        //find next highest priority operator
        foreach ($operatorMap as $operatorGroup) {
            //when there's multiple operators in the group, we have to check for all of them before doing anything
            while (true) {
                $indexFound = PHP_INT_MAX;
                $opFound = null;
                foreach ($operatorGroup as $operator) {
                    $index = array_search($operator->symbol, $tokens, true);
                    if ($index !== false && $index < $indexFound) {
                        //technically this check should be elsewhere,
                        //but the only case doesn't have any other operator in the group, so it works
                        if ($operator->isRightAssociative) {
                            $index = array_slice(array_keys($tokens, $operator->symbol, true), -1, 1)[0];
                        }
                        $opFound = $operator;
                        $indexFound = $index;
                    }
                }
                if (is_null($opFound)) {
                    break;
                }
                ($opFound->processor)($tokens, $indexFound);
            }
        }
    }

    return null;
}
