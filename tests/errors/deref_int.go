// ERROR 8: invalid indirect of x (type int)
package main

import "fmt"

func main() {
	x := 3
	fmt.Println(*x)
}
